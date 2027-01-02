/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "quanta/Embed.h"
#include "solar/css/RareString.h"
#include "solar/css/Registry.h"
#include "solar/css/Selectors.h"
#include "solar/css/Syntax.h"
#include "solar/dom/Node.h"

// The CSS Object Model (https://drafts.csswg.org/cssom/): style sheets, their rules and declaration blocks, as
// objects of the same heap the DOM lives in. Script holds the very cells that the engine reads its style from.
namespace solar::style {
class CompiledSelector;
}

namespace solar::css {

struct CssRule;
struct CssStyleSheet;
struct CssDeclarations;
struct MediaList;
struct CssRuleList;

// The kinds of rule. The first values are CSSRule.type's.
enum class RuleKind : uint8_t {
  Style = 1,
  Import = 3,
  Media = 4,
  FontFace = 5,
  Page = 6,
  Keyframes = 7,
  Keyframe = 8,
  Namespace = 10,
  CounterStyle = 11,
  Supports = 12,
  LayerBlock = 100,
  LayerStatement,
  Property,
  Container,
  Scope,
  StartingStyle,
  NestedDeclarations,
  FontPaletteValues,
  PositionTry,
};

// One declaration of a block: its name (lowercased for a known property, as written for a custom one), its
// value as the text it serializes to, and its priority.
struct DeclarationEntry {
  std::string name;
  std::string value;
  bool important = false;
  // A longhand set by a shorthand with a var() in it has no value of its own until the variable is known: it reads as
  // empty, and the shorthand's text is kept here.
  RareString pendingShorthand;
  RareString pendingText;
  dom::Name base;  // what a relative url() in the value is taken against, when it is computed (the few addresses of a page's sheets: one copy of each)
};

// The declarations of a block, made when they are first asked for. A plain declaration of a style rule (no custom property, no var(), nothing about animations, no keyword that takes its value
// from elsewhere) is kept as the text `Apply` is given (name, value, priority) until the rule is one an element matches or script reads: a page has tens of thousands of rules, most of
// which no element ever matches, and a declaration made (a shorthand into its longhands) is a hundred bytes and more where the text of it is thirty. Where the whole of the rules is
// looked at for what they declare (animations, pseudo-elements, custom properties), a rule that has not been made has declared none of it by what it was let to be.
struct CssDeclarations;
}  // namespace solar::css
namespace solar::style {
struct Block;
}
namespace solar::css {

class DeclarationItems {
 public:
  using Vec = std::vector<DeclarationEntry>;
  explicit DeclarationItems(CssDeclarations*) {}  // (always the `items` of its block: see Owner)
  DeclarationItems(const DeclarationItems&) = delete;
  DeclarationItems& operator=(const DeclarationItems&) = delete;
  ~DeclarationItems() { DropPending(); }
  // What a block kept as text holds that the whole of the rules is looked at for (see PendingKind in Cssom.cpp).
  // (kContent: a content declaration, what ::before and ::after are made for; kForPseudo is that or a var(), which a shorthand may be pending on.)
  enum : uint8_t { kNotPlain = 1, kAnimation = 2, kForPseudo = 4, kStartsAnimation = 8, kContent = 16 };
  // Whether the declarations are still the text they were given as, which looking at them would make.
  bool Pending() const { return pending_ != 0; }
  // Kept as text, and plain: nothing in it is anything the whole of the rules is looked at for (no custom property, var(), animation or content).
  bool Lazy() const { return pending_ != 0 && !(flags_ & kNotPlain); }
  uint8_t PendingFlags() const { return pending_ ? flags_ : 0; }
  // The text of a block that is kept as text, to look for a name in: records of a letter for the priority, the name, \x1f, the value, apart by \x1e; or the block as its
  // sheet has it (see SetPendingRange).
  std::string_view PendingText() const;
  void SetPending(std::string text, uint8_t flags = 0) {
    Forget();
    DropPending();
    pending_ = reinterpret_cast<uintptr_t>(new std::string(std::move(text)));
    flags_ = flags;
  }
  // The block is the text at `offset` of the sheet of the rule the block is of, `length` bytes, as it was parsed (its source), read again when it is made: not a copy of it
  // (a rule of a big site's sheet kept a hundred bytes of it, and the sheet's text is kept whole by the network anyway).
  void SetPendingRange(uint32_t offset, uint32_t length, uint8_t flags) {
    Forget();
    DropPending();
    pending_ = (static_cast<uintptr_t>(length) << 33) | (static_cast<uintptr_t>(offset) << 1) | 1;
    flags_ = flags;
  }
  bool PendingIsRange() const { return pending_ & 1; }
  // The block as the style engine takes it, made when first asked for; let go when the declarations change (see CssDeclarations::Changed).
  const style::Block& Compiled() const;
  void Forget() {
    compiled_.reset();
    ++generation_;
  }
  // Another number after each change of the declarations.
  uint32_t Generation() const { return generation_; }
  Vec& vec() { Force(); return items_; }
  const Vec& vec() const { Force(); return items_; }
  operator Vec&() { return vec(); }
  operator const Vec&() const { return vec(); }
  size_t size() const { return vec().size(); }
  bool empty() const { return !pending_ && items_.empty(); }
  DeclarationEntry& operator[](size_t i) { return vec()[i]; }
  const DeclarationEntry& operator[](size_t i) const { return vec()[i]; }
  Vec::iterator begin() { return vec().begin(); }
  Vec::iterator end() { return vec().end(); }
  Vec::const_iterator begin() const { return vec().begin(); }
  Vec::const_iterator end() const { return vec().end(); }
  DeclarationEntry& back() { return vec().back(); }
  void push_back(DeclarationEntry entry) { Forget(); vec().push_back(std::move(entry)); }
  Vec::iterator erase(Vec::iterator at) { Forget(); return vec().erase(at); }
  Vec::iterator erase(Vec::iterator from, Vec::iterator to) { Forget(); return vec().erase(from, to); }
  template <class... A> Vec::iterator insert(A&&... a) { Forget(); return vec().insert(std::forward<A>(a)...); }
  void clear() { Forget(); DropPending(); flags_ = 0; items_.clear(); }
  void shrink_to_fit() { items_.shrink_to_fit(); }
  DeclarationItems& operator=(Vec other) { Forget(); DropPending(); flags_ = 0; items_ = std::move(other); return *this; }
  // What a block kept as a range of its sheet's text is made now: its sheet is about to let go of the rule (or of the text).
  void MakeNow() const { if (PendingIsRange()) Force(); }

 private:
  void Force() const;
  CssDeclarations* Owner() const;  // the block it is the items of (found from where it is in it, not kept: a block of a rule is a cell of 128 bytes and not 136)
  std::string_view RangeText() const;  // a range's text in the sheet
  void DropPending() const {
    if (pending_ && !(pending_ & 1)) delete reinterpret_cast<std::string*>(pending_);
    pending_ = 0;
  }
  // Kept as text: 0 none; a std::string of records that it owns; or, with the low bit set, a range of the sheet's text (offset in the next 32 bits, length in the rest).
  mutable uintptr_t pending_ = 0;
  mutable Vec items_;
  mutable std::shared_ptr<const style::Block> compiled_;
  uint32_t generation_ = 0;
  uint8_t flags_ = 0;
};

// A CSSStyleDeclaration: the declarations of a style rule, a style attribute, or the computed style of an element.
struct CssDeclarations : Quanta::DOMObject {
  DeclarationItems items{this};
  CssRule* parentRule = nullptr;
  bool readonly = false;                  // computed style
  bool updatingAttribute = false;
  // getComputedStyle's: the element the values are the computed ones of, read when they are asked for.
  // Only those objects have it, so it is made for them and the others keep one pointer.
  // (With the element of a style attribute: what few blocks have, apart, so that a block of a rule is a cell of 128 bytes and not 160.)
  struct Computed {
    dom::Element* element = nullptr;
    Quanta::Context* context = nullptr;
    std::string pseudo;   // "before", "after"...: the style of the pseudo-element
    dom::Element* owner = nullptr;  // the style attribute's element
  };
  dom::Element* ownerElement() const { return computed_ ? computed_->owner : nullptr; }
  void SetOwnerElement(dom::Element* element) { if (element || computed_) ComputedMut().owner = element; }
  dom::Element* computedElement() const { return computed_ ? computed_->element : nullptr; }
  Quanta::Context* computedContext() const { return computed_->context; }
  const std::string& computedPseudo() const { return computed_->pseudo; }
  Computed& ComputedMut() { if (!computed_) computed_ = std::make_unique<Computed>(); return *computed_; }
  std::unique_ptr<Computed> computed_;

  // The CSSOM serialization of the block: "a: b; c: d !important;".
  std::string Serialize() const;
  // Replaces the declarations with those in `text`.
  void SetText(Quanta::Context& ctx, std::string_view text);
  // Adds or replaces a declaration (with the order the standard asks for); false if the value is invalid.
  bool Set(Quanta::Context& ctx, const std::string& name, const std::string& value, bool important);
  std::string Remove(Quanta::Context& ctx, const std::string& name);
  const DeclarationEntry* Find(const std::string& name) const;
  // A declaration of a property (a shorthand is expanded into its longhands); false if the value is not valid for it.
  bool Apply(const std::string& name, const std::string& text, bool important);
  // Whether the block is a rule's descriptors (@font-face, @font-palette-values): what it holds are not properties.
  bool IsDescriptorBlock() const;
  // The address relative urls in the declarations are taken against.
  std::string BaseUrl() const;
  // What getPropertyValue and getPropertyPriority answer; a shorthand is answered from its longhands.
  std::string ValueOf(const std::string& name) const;
  std::string PriorityOf(const std::string& name) const;
  // Told to the owner: a style attribute is rewritten, a rule's sheet is marked changed.
  void Changed(Quanta::Context& ctx);

  // The legacy platform object hooks: style[0], style.color, style["background-color"], style.cssFloat.
  static bool IndexedGetter(Quanta::Context& ctx, CssDeclarations& self, uint32_t index, Quanta::Value& out);
  static uint32_t IndexedLength(Quanta::Context&, CssDeclarations& self);
  static bool NamedGetter(Quanta::Context& ctx, CssDeclarations& self, const std::string& name, Quanta::Value& out);
  static void NamedSetter(Quanta::Context& ctx, CssDeclarations& self, const std::string& name, const Quanta::Value& value);
  static std::vector<std::string> NamedKeys(Quanta::Context&, CssDeclarations&) { return {}; }
  static constexpr bool LegacyUnenumerableNamedProperties = true;

  void Visit(Quanta::Visitor& visitor);
};

// The property a CSSStyleDeclaration attribute name stands for ("backgroundColor", "cssFloat", "webkitFoo",
// "background-color"), dashed and lowercase, or empty if it stands for none.
std::string PropertyForIdlName(const std::string& name);

struct MediaList : Quanta::DOMObject {
  std::vector<std::string> queries;  // each serialized
  CssStyleSheet* ownerSheet = nullptr;
  CssRule* ownerRule = nullptr;

  std::string Text() const;
  void SetText(std::string_view text);
  static bool IndexedGetter(Quanta::Context& ctx, MediaList& self, uint32_t index, Quanta::Value& out);
  static uint32_t IndexedLength(Quanta::Context&, MediaList& self) { return static_cast<uint32_t>(self.queries.size()); }
  void Visit(Quanta::Visitor& visitor);
};

struct CssRule : Quanta::DOMObject {
  CssRule* parentRule = nullptr;
  CssStyleSheet* parentSheet = nullptr;

  // Style rule, page rule, font-face, keyframe, counter-style, property, nested declarations: a block of declarations. A style rule's block of plain declarations is a range
  // of its sheet's text until something asks for the block itself (an element the rule is for, script): the block, a cell of 128 bytes, is made then. Of the tens of thousands
  // of rules of a big site, most never are.
  class RuleStyle {
   public:
    RuleStyle() = default;
    RuleStyle(const RuleStyle&) = delete;
    RuleStyle& operator=(const RuleStyle&) = delete;
    RuleStyle& operator=(CssDeclarations* declarations) {
      bits_ = reinterpret_cast<uintptr_t>(declarations);
      return *this;
    }
    // The block, made now if it is still a range (with the sheet's realm).
    CssDeclarations* Get() const;
    CssDeclarations* operator->() const { return Get(); }
    CssDeclarations& operator*() const { return *Get(); }
    // The block if it is made; null while it is a range.
    CssDeclarations* Made() const { return bits_ & 1 ? nullptr : reinterpret_cast<CssDeclarations*>(bits_); }
    explicit operator bool() const { return bits_ != 0; }
    bool IsRange() const { return bits_ & 1; }
    // What DeclarationItems says of its block, without making it: whether it is kept as text, whether that is plain, its flags, its text.
    bool Pending() const;
    bool Lazy() const;
    uint8_t PendingFlags() const;
    std::string_view PendingText() const;
    uint32_t Generation() const;
    // A range of the sheet's text, `flags` as DeclarationItems keeps them (at most 29 bits of offset and of length).
    void SetRange(uint32_t offset, uint32_t length, uint8_t flags) { bits_ = (static_cast<uintptr_t>(length) << 35) | (static_cast<uintptr_t>(offset) << 6) | (static_cast<uintptr_t>(flags & 31) << 1) | 1; }
    static constexpr size_t kMostRange = size_t{1} << 29;

   private:
    uint32_t Offset() const { return static_cast<uint32_t>((bits_ >> 6) & ((1u << 29) - 1)); }
    uint32_t Length() const { return static_cast<uint32_t>(bits_ >> 35); }
    const CssRule* Owner() const;
    mutable uintptr_t bits_ = 0;
  };
  RuleStyle style;
  // Style rule: its selector list, parsed (its text is made from it when it is asked for: SelectorTextOf). A page rule's selector text is among the extras.
  // They can sleep: a rule of a sheet's text that no element has looked at for a while keeps what the rule sets need of it (SleepingSelectors) and not the selectors, which
  // are parsed again from the text (the prelude) when anything asks for them. Of a big page's tens of thousands of rules most are never looked at: the selectors were three
  // hundred and fifty bytes of each (see css::SleepRules).
  class RuleSelectors {
   public:
    RuleSelectors() = default;
    RuleSelectors(const RuleSelectors&) = delete;
    RuleSelectors& operator=(const RuleSelectors&) = delete;
    ~RuleSelectors() { Drop(); }
    RuleSelectors& operator=(std::shared_ptr<SelectorList> list) {
      Drop();
      if (list) bits_ = reinterpret_cast<uintptr_t>(new std::shared_ptr<SelectorList>(std::move(list))) | kShared;
      return *this;
    }
    explicit operator bool() const { return bits_ != 0; }
    // (These wake them.)
    SelectorList& operator*() const { return *get(); }
    SelectorList* operator->() const { return get(); }
    SelectorList* get() const {
      if (Asleep()) Wake();
      return (bits_ & kShared) ? HeldShared()->get() : reinterpret_cast<SelectorList*>(bits_);
    }
    // (Shared with the rules nested in it, whose & it stands for: held as a shared_ptr from then on.)
    const std::shared_ptr<SelectorList>& Shared() const;
    bool Asleep() const { return (bits_ & kAsleep) != 0; }
    const SleepingSelectors* Sleeping() const { return Asleep() ? reinterpret_cast<const SleepingSelectors*>(bits_ & ~kTags) : nullptr; }
    // How many there are, without waking them.
    size_t Count() const { return Asleep() ? Sleeping()->count : bits_ ? get()->size() : 0; }
    // Whether anything but the rule holds them.
    bool HeldElsewhere() const { return (bits_ & kShared) && HeldShared()->use_count() != 1; }
    // They as they are, or parsed again into `scratch` and left asleep (for a look at all of a sheet's rules).
    const SelectorList& Peek(std::optional<SelectorList>& scratch) const;
    // Only while they are awake, held by nothing else, and the rule has its prelude.
    void Sleep(SleepingSelectors* summary);
    void Wake() const;
    // They as they were parsed from the text: null where they can not be.
    std::optional<SelectorList> Reparse() const;
    // Where the prelude is in the sheet's text (without the {): while they sleep, as they keep it; while they are awake, from where the block's text is.
    bool PreludeOf(uint32_t& offset, uint16_t& length) const;

   private:
    // Eight bytes (the rule is a cell of 112): the list the rule owns alone, a shared_ptr to it (kShared), or what they keep while they sleep (kAsleep).
    static constexpr uintptr_t kAsleep = 1, kShared = 2, kTags = 3;
    std::shared_ptr<SelectorList>* HeldShared() const { return reinterpret_cast<std::shared_ptr<SelectorList>*>(bits_ & ~kTags); }
    void Drop();
    const CssRule* Owner() const;
    mutable uintptr_t bits_ = 0;
  };
  RuleSelectors selectors;
  // What a style rule needs of an element at the least, one key (an id, a class or a type) for each of its selectors: worked out when it is first looked at, and kept
  // beside the rule (seventy-three bytes in every rule of a page that has tens of thousands, whether or not anything has looked).
  struct Quick {
    std::vector<uint64_t> keys;
    std::vector<uint64_t> markers;  // and the pseudo-element each selector ends in (0: none)
    std::vector<std::vector<uint64_t>> ancestors;  // for each selector, the keys the elements around the one it is for must have
    uint8_t state = 0;  // 0: not worked out; 1: every selector has a key; 2: some has none
    // `selectors` compiled, one for each, for the rule sets (a sheet that many shadow trees adopt is in a set for each of them): made when an element first looks at the rule.
    std::shared_ptr<const std::vector<style::CompiledSelector>> compiled;
  };
  mutable std::unique_ptr<Quick> quick_;
  Quick& QuickMut() const { if (!quick_) quick_ = std::make_unique<Quick>(); return *quick_; }
  std::shared_ptr<const std::vector<style::CompiledSelector>>& Compiled() const { return QuickMut().compiled; }
  void ForgetCompiled() { if (quick_) quick_->compiled.reset(); }
  const std::vector<uint64_t>& quickKeys() const { static const std::vector<uint64_t> none; return quick_ ? quick_->keys : none; }
  const std::vector<uint64_t>& quickMarkers() const { static const std::vector<uint64_t> none; return quick_ ? quick_->markers : none; }
  const std::vector<std::vector<uint64_t>>& quickAncestors() const { static const std::vector<std::vector<uint64_t>> none; return quick_ ? quick_->ancestors : none; }
  uint8_t quickState() const { return quick_ ? quick_->state : 0; }
  // Grouping rules (media, supports, layer, container, scope, starting-style, style rules with nested rules,
  // keyframes, page rules with margin rules): the rules in them. (One pointer where there are none, as for nearly every style rule: the rules of a big site are tens of
  // thousands, and a rule is a cell of the heap's size classes, where 24 bytes less made it 128 and not 160.)
  class RuleChildren {
   public:
    using Vec = std::vector<CssRule*>;
    RuleChildren() = default;
    RuleChildren(const RuleChildren& other) : v_(other.v_ && !other.v_->empty() ? std::make_unique<Vec>(*other.v_) : nullptr) {}
    RuleChildren& operator=(const RuleChildren& other) {
      if (this != &other) v_ = other.v_ && !other.v_->empty() ? std::make_unique<Vec>(*other.v_) : nullptr;
      return *this;
    }
    RuleChildren& operator=(Vec other) {
      v_ = other.empty() ? nullptr : std::make_unique<Vec>(std::move(other));
      return *this;
    }
    operator const Vec&() const { return Get(); }
    const Vec& Get() const { return v_ ? *v_ : Empty(); }
    Vec& Mut() {
      if (!v_) v_ = std::make_unique<Vec>();
      return *v_;
    }
    bool empty() const { return !v_ || v_->empty(); }
    size_t size() const { return v_ ? v_->size() : 0; }
    CssRule* operator[](size_t i) const { return (*v_)[i]; }
    CssRule*& operator[](size_t i) { return (*v_)[i]; }
    CssRule* front() const { return v_->front(); }
    CssRule* back() const { return v_->back(); }
    Vec::const_iterator begin() const { return Get().begin(); }
    Vec::const_iterator end() const { return Get().end(); }
    Vec::iterator begin() { return v_ ? v_->begin() : Empty().begin(); }
    Vec::iterator end() { return v_ ? v_->end() : Empty().end(); }
    void push_back(CssRule* rule) { Mut().push_back(rule); }
    // (By the place: an iterator taken while there were none is of the empty list, not of the one made for the rule.)
    Vec::iterator insert(Vec::const_iterator at, CssRule* rule) {
      const auto place = at - Get().begin();
      Vec& list = Mut();
      return list.insert(list.begin() + place, rule);
    }
    Vec::iterator erase(Vec::const_iterator at) { return Mut().erase(at); }
    Vec::iterator erase(Vec::const_iterator from, Vec::const_iterator to) {
      if (from == to) return begin() + (from - Get().begin());
      return Mut().erase(from, to);
    }
    void clear() { v_.reset(); }
    void reserve(size_t n) { if (n) Mut().reserve(n); }
    void shrink_to_fit() { if (v_) v_->shrink_to_fit(); }

   private:
    static Vec& Empty() {
      static Vec none;
      return none;
    }
    std::unique_ptr<Vec> v_;
  };
  RuleChildren rules;
  // Media rule, import rule: the media (among the extras: a style rule has none).
  MediaList* media() const { return extras_ ? extras_->media : nullptr; }
  void SetMedia(MediaList* list) { ExtrasMut().media = list; }
  // What a few kinds of rule have and a style rule does not (the layer of an import or a layer rule, the conditions of an import, a supports rule and a container rule, the
  // bounds of a scope rule, the sheet an import brought in): made for the rule that has one.
  struct Extras {
    MediaList* media = nullptr;  // see media()
    RareString layerName;       // import and layer rules: the layer, a layer statement: the names, comma-separated
    RareString supportsText;    // import rule's supports(), supports rule's condition, container rule's condition
    RareString containerName, containerQuery;  // a container rule: the name, and the condition, when there is one query
    std::shared_ptr<SelectorList> scopeStart, scopeEnd;  // scope rule: <scope-start> and <scope-end> (none: absent)
    CssStyleSheet* importedSheet = nullptr;  // an import rule: the sheet it brought in
    RareString href;            // import rule: the address
    RareString prefix, namespaceUri;  // namespace rule
    RareString name;            // keyframes rule, property rule, counter-style, layer block: the name. Keyframe rule: the key text
    RareString prelude;         // the prelude of a rule this module keeps as written (container, scope, page): its serialization
    RareString selectorText;    // a page rule's selector text
    CssRuleList* ruleList = nullptr;  // cssRules, once script has asked for it
    std::unique_ptr<RegisteredProperty> registered;  // a property rule: what it registers, if it is a valid one
    uint32_t selectorsChanged = 0;
  };
  std::unique_ptr<Extras> extras_;
  Extras& ExtrasMut() { if (!extras_) extras_ = std::make_unique<Extras>(); return *extras_; }
  const RareString& layerName() const { static const RareString none; return extras_ ? extras_->layerName : none; }
  const RareString& supportsText() const { static const RareString none; return extras_ ? extras_->supportsText : none; }
  const RareString& containerName() const { static const RareString none; return extras_ ? extras_->containerName : none; }
  const RareString& containerQuery() const { static const RareString none; return extras_ ? extras_->containerQuery : none; }
  const std::shared_ptr<SelectorList>& scopeStart() const { static const std::shared_ptr<SelectorList> none; return extras_ ? extras_->scopeStart : none; }
  const std::shared_ptr<SelectorList>& scopeEnd() const { static const std::shared_ptr<SelectorList> none; return extras_ ? extras_->scopeEnd : none; }
  const RareString& href() const { static const RareString none; return extras_ ? extras_->href : none; }
  const RareString& prefix() const { static const RareString none; return extras_ ? extras_->prefix : none; }
  const RareString& namespaceUri() const { static const RareString none; return extras_ ? extras_->namespaceUri : none; }
  const RareString& name() const { static const RareString none; return extras_ ? extras_->name : none; }
  const RareString& prelude() const { static const RareString none; return extras_ ? extras_->prelude : none; }
  CssStyleSheet* importedSheet() const { return extras_ ? extras_->importedSheet : nullptr; }
  // Scope rule: <scope-start> and <scope-end> (none: absent).
  RuleKind kind = RuleKind::Style;  // (beside the other small ones: a page has tens of thousands of rules)
  bool isNested = false;  // a style rule inside another
  // How far before its block's text (after the {) in its sheet's text its prelude starts, where it was parsed from there and can be parsed from it again (0: it can not): what
  // its selectors are made from again when they wake (see RuleSelectors). (Two bytes: the rule is a cell of 128 bytes.)
  uint16_t preludeReach = 0;
  // How many times script has given a style rule other selectors.
  uint32_t selectorsChanged() const { return extras_ ? extras_->selectorsChanged : 0; }
  // No other rule has had it: what is kept of a rule is not taken for one that came to the same address.
  static uint32_t NextSerial() {
    static uint32_t last = 0;
    return ++last;
  }
  const uint32_t serial = NextSerial();
  const RareString& selectorText() const { static const RareString none; return extras_ ? extras_->selectorText : none; }
  CssRuleList* ruleList() const { return extras_ ? extras_->ruleList : nullptr; }
  RegisteredProperty* registered() const { return extras_ ? extras_->registered.get() : nullptr; }

  std::string CssText() const;
  // What selectorText answers: the serialization of the selectors of a style rule, made when it is asked for (a page has tens of thousands of rules, which almost none is asked of).
  std::string SelectorTextOf() const;
  // A keyframes rule is indexable by its keyframes.
  static bool IndexedGetter(Quanta::Context& ctx, CssRule& self, uint32_t index, Quanta::Value& out);
  static uint32_t IndexedLength(Quanta::Context&, CssRule& self) { return self.kind == RuleKind::Keyframes ? static_cast<uint32_t>(self.rules.size()) : 0; }
  void Visit(Quanta::Visitor& visitor);
};

// A rule taken out of its sheet or its parent rule: nothing holds it any more.
void DetachRule(CssRule* rule);
// The rules of the sheet (and of the sheets that import it) changed: see CssStyleSheet::rulesStamp.
void TouchRules(CssStyleSheet* sheet);

struct CssRuleList : Quanta::DOMObject {
  CssStyleSheet* ownerSheet = nullptr;
  CssRule* ownerRule = nullptr;

  const std::vector<CssRule*>& Rules() const;
  static bool IndexedGetter(Quanta::Context& ctx, CssRuleList& self, uint32_t index, Quanta::Value& out);
  static uint32_t IndexedLength(Quanta::Context&, CssRuleList& self) { return static_cast<uint32_t>(self.Rules().size()); }
  void Visit(Quanta::Visitor& visitor);
};

// document.styleSheets: the sheets of the document's style and link elements, in tree order, as they are now.
struct StyleSheetList : Quanta::DOMObject {
  dom::Node* document = nullptr;  // the document, or the shadow root, whose style and link elements these are the sheets of
  const std::vector<CssStyleSheet*>& Sheets() const;
  static bool IndexedGetter(Quanta::Context& ctx, StyleSheetList& self, uint32_t index, Quanta::Value& out);
  static uint32_t IndexedLength(Quanta::Context&, StyleSheetList& self) { return static_cast<uint32_t>(self.Sheets().size()); }
  void Visit(Quanta::Visitor& visitor) { visitor.Mark(document); }
  // What Sheets() found, good while no element gets or loses a sheet and the tree is what it was (a loop over document.styleSheets walked the whole document at each step).
  // Not traced: a sheet is kept by its element, and one that goes changes the first number.
  mutable std::vector<CssStyleSheet*> kept;
  mutable uint64_t keptOwners = 0, keptStructure = 0;
};

struct CssStyleSheet : Quanta::DOMObject {
  // Another number each time its rules change (a rule put in or taken out, a selector or a block changed, the text parsed again, an import brought in), that no other sheet has had:
  // what is worked out of the whole of its rules is kept with it while it is the same (see TouchRules).
  uint64_t rulesStamp = NextRulesStamp();
  static uint64_t NextRulesStamp() {
    static uint64_t last = 0;
    return ++last;
  }
  Quanta::Context* context = nullptr;  // its realm's (a rule's block is made with it: see CssRule::RuleStyle)
  // The text the rules were parsed from: the blocks of its style rules are ranges of it until they are made (see DeclarationItems::SetPendingRange).
  std::shared_ptr<const std::string> source;
  std::string type = "text/css";
  std::string href;           // absent (null) for an inline sheet: hasHref says which
  bool hasHref = false;
  dom::Node* ownerNode = nullptr;
  CssStyleSheet* parentSheet = nullptr;
  CssRule* ownerRule = nullptr;
  std::string title;
  bool hasTitle = false;
  MediaList* media = nullptr;
  bool disabled = false;
  bool alternate = false;
  bool pendingAttach = false;      // made for an element (or an @import) that is to have it: what it changes is told when it has it (see NoteSheetAttached)
  bool additiveAnnounced = false;  // it came into the document as new rules only, and style made what that changed for the elements it can be for (not for all of them)
  std::vector<CssRule*> rules;
  CssRuleList* ruleList = nullptr;
  std::string baseUrl;
  bool constructed = false;
  bool originClean = true;
  bool disallowImport = false;
  dom::Document* constructorDocument = nullptr;

  void Visit(Quanta::Visitor& visitor);
};

// The declarations of a style attribute or of a declaration block's text, expanded into longhands.
std::vector<DeclarationEntry> ParseDeclarationList(std::string_view text);
// A declaration added to a list of entries: false if its value is not valid for the property.
// The base of the sheet being parsed, for the declarations made before their rules know their sheet.
void SetParsingBase(const std::string& base);
bool ApplyDeclaration(std::vector<DeclarationEntry>& items, const std::string& name, const std::string& text, bool important);

// ---- Making them ----

CssStyleSheet* NewStyleSheet(Quanta::Context& ctx);
CssRule* NewRule(Quanta::Context& ctx, RuleKind kind);
CssDeclarations* NewDeclarations(Quanta::Context& ctx);
// Whether @position-try takes the property.
bool IsPositionTryProperty(const std::string& name);
// The declarations of a @position-try rule (a CSSPositionTryDescriptors).
CssDeclarations* NewPositionTryDeclarations(Quanta::Context& ctx);
MediaList* NewMediaList(Quanta::Context& ctx);
CssRuleList* NewRuleList(Quanta::Context& ctx);
StyleSheetList* NewStyleSheetList(Quanta::Context& ctx, dom::Node* document);

// Fills a sheet with the rules of `text`: "parse a CSS style sheet".
void ParseSheetInto(Quanta::Context& ctx, CssStyleSheet* sheet, std::string_view text);
// The same from a text that is kept elsewhere too (the network's copy of what it fetched): the sheet keeps that one as its source, not a copy of it.
void ParseSheetInto(Quanta::Context& ctx, CssStyleSheet* sheet, std::shared_ptr<const std::string> text);
// "parse a rule" for insertRule: the rule `text` is, or null when it is not one. `error` is the name of the
// DOMException to throw ("SyntaxError", "HierarchyRequestError", "InvalidStateError") when it is.
CssRule* ParseRuleText(Quanta::Context& ctx, std::string_view text, CssStyleSheet* sheet, CssRule* parent, size_t index, std::string& error);

// "insert a CSS rule" and "remove a CSS rule" into the rules of a sheet or of a grouping rule. The error is a
// DOMException's name, empty if there is none.
std::string InsertRule(Quanta::Context& ctx, CssStyleSheet* sheet, CssRule* parent, std::string_view text, uint32_t index, uint32_t& result);
std::string DeleteRule(Quanta::Context& ctx, CssStyleSheet* sheet, CssRule* parent, uint32_t index);

// A keyframe selector as it is written back: from and to as percentages. Nothing if it is not a list of them.
std::optional<std::string> NormalizeKeyText(const std::string& text);
// A keyframe rule from its parsed form; null when it is not one.
CssRule* BuildKeyframe(Quanta::Context& ctx, const Rule& frame, CssStyleSheet* sheet, CssRule* parent);

// Whether a property name is one this engine knows (or a custom property), lowercased in `name` if so.
bool NormalizePropertyName(std::string& name);

// Checks the namespaces a selector list names against the sheet's @namespace rules (and drops the any-namespace prefix when no
// default is declared); false if a prefix is not declared.
bool ResolveNamespaces(SelectorList& list, const CssStyleSheet* sheet);
// How many style rules have their selectors asleep (see CssRule::RuleSelectors).
size_t SleepingRules();

// ---- Loading ----

using SheetLoader = std::function<std::optional<std::string>(const std::string& absoluteUrl)>;
// Loads the style sheets that the @import rules of `sheet` name, and theirs in turn: each rule's styleSheet is the sheet,
// or null where it could not be had. A sheet that imports one it is already in the middle of is not loaded again.
void ProcessImports(Quanta::Context& ctx, CssStyleSheet* sheet, const SheetLoader& load, int depth = 0);
// The loader that an @import inserted with insertRule is fetched with.
void SetSheetLoader(SheetLoader loader);
// What loads a font (a font is asked for with CORS, a style sheet without): when none is set, the sheet loader does.
void SetFontLoader(SheetLoader loader);
// For layout, which does not wait for a font: true where the font at `url` is not here yet (it is then asked for, and `arrived`, if given, is called when it has come or failed).
// With an empty url: whether the environment does this at all.
using FontPendingProbe = std::function<bool(const std::string& url, std::function<void()> arrived)>;
void SetFontPendingProbe(FontPendingProbe probe);
const SheetLoader& GetFontLoader();
// Whatever was set, for what else needs to fetch (font files).
const SheetLoader& GetSheetLoader();
// A sheet for a link element, made of the text at `address`.
CssStyleSheet* NewLinkedSheet(Quanta::Context& ctx, dom::Element* link, const std::string& address, const std::string& text);
CssStyleSheet* NewLinkedSheet(Quanta::Context& ctx, dom::Element* link, const std::string& address, std::shared_ptr<const std::string> text);

// ---- Feature queries ----

// CSS.supports(property, value): whether the engine takes the declaration.
bool SupportsDeclaration(const std::string& property, const std::string& value);
// The condition of @supports and CSS.supports(condition): its truth, false for one that is not a <supports-condition>.
bool SupportsCondition(const ComponentValues& condition);

// ---- Binding ----

// Defines the CSSOM interfaces in a realm; the prototypes are kept there for NewRule and the rest.
void DefineCssomClasses(Quanta::Context& ctx);
// window.matchMedia and MediaQueryList.
void DefineMediaQueryList(Quanta::Context& ctx);
// Defines the native that the CSS namespace's supports() is (as __solarCssSupports, for the script that makes CSS to take).
void InstallCssSupports(Quanta::Context& ctx);
// The StyleSheet of a <style> or <link> element, made and parsed on demand; null if the element has none.
CssStyleSheet* StyleSheetOfElement(Quanta::Context& ctx, dom::Element* element);
// Re-reads the sheet of an element whose text, type or media changed (<style>), or that was inserted or removed.
void UpdateStyleElement(Quanta::Context& ctx, dom::Element* element);
// The style attribute of an element changed: its CSSStyleDeclaration, if script has one, follows.
void StyleAttributeChanged(dom::Element* element);

}  // namespace solar::css
