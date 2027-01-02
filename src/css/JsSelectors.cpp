/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "solar/web/BuiltinScripts.h"
#include "solar/css/CssBindings.h"
#include "solar/css/Cssom.h"
#include "solar/css/Selectors.h"
#include "solar/css/Tokenizer.h"
#include "solar/dom/NodeBindingsInternal.h"
#include "solar/style/Selector.h"

namespace solar::css {

namespace qe = Quanta::Embed;
using Quanta::Context;
using Quanta::DOMObject;
using Quanta::Object;
using Quanta::Value;


namespace {

// The selector in `args[0]` (a selector asked for again is not parsed again: scripts ask the same few over and over), or null with the exception pending.
std::shared_ptr<const SelectorList> ParseArgument(Context& ctx, qe::Args args, const char* member) {
  if (args.empty()) {
    qe::ThrowTypeError(ctx, std::string("Failed to execute '") + member + "': 1 argument required, but only 0 present.");
    return nullptr;
  }
  const std::string text = qe::ToWtf8(ctx, args[0]);
  if (qe::HasException(ctx)) return nullptr;
  static thread_local std::unordered_map<std::string, std::shared_ptr<const SelectorList>> parsed;
  const auto found = parsed.find(text);
  if (found != parsed.end()) return found->second;
  std::optional<SelectorList> list = ParseSelectorList(text);
  if (!list) {
    dom::Throw(ctx, {"SyntaxError", "Failed to execute '" + std::string(member) + "': '" + text + "' is not a valid selector."});
    return nullptr;
  }
  if (parsed.size() >= 2000) parsed.clear();
  return parsed[text] = std::make_shared<const SelectorList>(std::move(*list));
}

// The id of a selector that is nothing but `#id`, or null.
const std::string* OnlyId(const SelectorList& list) {
  if (list.size() != 1) return nullptr;
  const ComplexSelector& selector = list.front();
  if (selector.compounds.size() != 1 || !selector.combinators.empty() || selector.relative || selector.implicitNesting || selector.hideNesting) return nullptr;
  const CompoundSelector& compound = selector.compounds.front();
  if (compound.simples.size() != 1 || compound.simples.front().kind != SimpleSelector::Kind::Id) return nullptr;
  return &compound.simples.front().name.str();
}

// The class of a selector that is nothing but `.class`, or null.
const std::string* OnlyClass(const SelectorList& list) {
  if (list.size() != 1) return nullptr;
  const ComplexSelector& selector = list.front();
  if (selector.compounds.size() != 1 || !selector.combinators.empty() || selector.relative || selector.implicitNesting || selector.hideNesting) return nullptr;
  const CompoundSelector& compound = selector.compounds.front();
  if (compound.simples.size() != 1 || compound.simples.front().kind != SimpleSelector::Kind::Class) return nullptr;
  return &compound.simples.front().name.str();
}

// Whether the element has the class, as `.class` matches outside quirks (where a class is matched without case): by the classes style keeps split and hashed for
// it (style::AtomsOf), the hash asked before the text.
bool HasClassHashed(const dom::Element* element, uint32_t hash, const std::string& name) {
  const style::ElementAtoms& atoms = style::AtomsOf(element);
  for (const style::ElementAtoms::Class& c : atoms.List()) {
    if (c.hash == hash && c.length == name.size() && atoms.Classes().compare(c.start, c.length, name) == 0) return true;
  }
  return false;
}

// (As AtomsOf hashes a class.)
uint32_t ClassHash(const std::string& name) {
  uint32_t hash = 2166136261u;
  for (const char c : name) hash = (hash ^ static_cast<unsigned char>(c)) * 16777619u;
  return hash;
}

// Calls `f` with each element below `root` that has the class, in the order of the tree, until it answers false. (Through the matcher of any selector each of the
// 70,000 elements of a code view cost some 140 instructions: of a step that moves a highlighted line, the half that was not style and layout.)
template <class F>
void EachWithClass(dom::Node* root, const std::string& name, F&& f) {
  const uint32_t hash = ClassHash(name);
  for (dom::Node* node = root->NextInTree(root); node; node = node->NextInTree(root)) {
    if (node->IsElement() && HasClassHashed(static_cast<dom::Element*>(node), hash, name) && !f(static_cast<dom::Element*>(node))) return;
  }
}

// What querySelectorAll found last for a few classes in a document, kept while no node came or went in any tree since (dom::LinkVersion) and brought up to date with
// the elements whose class changed (dom::ClassChangesSince). "Take the highlight off every line that has it" is asked again and again of a page of 70,000
// elements, for the one that has it: each was a walk of all of them.
struct ClassFound {
  const dom::Document* document = nullptr;
  std::string name;
  std::vector<dom::Element*> elements;  // in the order of the tree
  uint64_t links = 0, classes = 0;
};

constexpr size_t kClassesKept = 4;
ClassFound* KeptClasses() {
  static thread_local ClassFound kept[kClassesKept];
  return kept;
}

// The elements of `document`'s tree (not of its shadow trees) that have the class, from what was kept, or null where it has to be walked.
const std::vector<dom::Element*>* KeptWithClass(const dom::Document* document, const std::string& name) {
  ClassFound* kept = KeptClasses();
  for (size_t i = 0; i < kClassesKept; ++i) {
    ClassFound& found = kept[i];
    if (found.document != document || found.name != name) continue;
    std::vector<dom::Element*> changed;
    if (found.links != dom::LinkVersion() || !dom::ClassChangesSince(found.classes, changed)) {
      found.document = nullptr;
      return nullptr;
    }
    const uint32_t hash = ClassHash(name);
    for (dom::Element* element : changed) {
      const dom::Node* top = element;
      while (top->parentNode) top = top->parentNode;
      if (top != document) continue;  // (in a shadow tree: never among them, as no node moved since)
      const bool has = HasClassHashed(element, hash, name);
      const auto at = std::lower_bound(found.elements.begin(), found.elements.end(), element, [](const dom::Element* a, const dom::Element* b) { return dom::TreeOrderLess(a, b); });
      const bool among = at != found.elements.end() && *at == element;
      if (has && !among) found.elements.insert(at, element);
      else if (!has && among) found.elements.erase(at);
    }
    found.classes = dom::ClassChangeCount();
    return &found.elements;
  }
  return nullptr;
}

// Keeps what a walk found, as of `links` and `classes` (read before it).
void KeepWithClass(const dom::Document* document, const std::string& name, const std::vector<dom::Node*>& elements, uint64_t links, uint64_t classes) {
  constexpr size_t kMost = 4096;  // (a longer list is not kept: it is the memory of a pointer for each)
  if (elements.size() > kMost) return;
  static thread_local size_t next = 0;
  ClassFound* kept = KeptClasses();
  ClassFound* slot = nullptr;
  for (size_t i = 0; i < kClassesKept && !slot; ++i) {
    if (kept[i].document == document && kept[i].name == name) slot = &kept[i];
  }
  if (!slot) slot = &kept[next++ % kClassesKept];
  slot->document = document;
  slot->name = name;
  slot->elements.clear();
  for (dom::Node* node : elements) slot->elements.push_back(static_cast<dom::Element*>(node));
  slot->links = links;
  slot->classes = classes;
  dom::KeepClassChanges();
}

// The elements of the tree of `self` that have the id, below it, in the order of the tree, found by the index of the ids of the document: for a node whose tree is the document's, and
// no quirks (an id is matched without case there). False where the tree has to be walked.
bool ElementsWithId(dom::Node* self, const std::string& id, bool quirks, std::vector<dom::Element*>& out) {
  if (quirks) return false;
  dom::Node* top = self;
  while (top->parentNode) top = top->parentNode;
  if (!top->IsDocument()) return false;
  if (const std::vector<dom::Element*>* found = dom::ElementsById(static_cast<dom::Document*>(top), id)) {
    for (dom::Element* element : *found) {
      if (element != self && (self == top || self->Contains(element))) out.push_back(element);
    }
  }
  return true;
}

// The subtrees a selector with an id to the left of its subject can find its subject in: "#comments .author", "ytd-comment #author-text span". Its subject is
// below an element with the id (each combinator from there on is a descendant or a child), and the elements with an id are known: the subtrees of those under
// `self` are walked and not the whole of it, and each element in them is still matched by the whole selector. False where the whole of `self` is walked: a
// list of more than one selector, no such id, quirks, a tree that is not the document's, or an element with the id that `self` is in (what is above `self` is
// matched too, so then any element of it may be one).
bool IdScopedRoots(dom::Node* self, const SelectorList& list, bool quirks, std::vector<dom::Element*>& roots) {
  if (quirks || list.size() != 1) return false;
  const ComplexSelector& selector = list.front();
  if (selector.relative || selector.implicitNesting || selector.hideNesting || selector.compounds.size() < 2 || selector.combinators.size() + 1 != selector.compounds.size()) return false;
  const std::string* id = nullptr;
  for (size_t k = selector.compounds.size() - 1; k-- > 0 && !id;) {
    const Combinator after = selector.combinators[k];
    if (after != Combinator::Descendant && after != Combinator::Child) return false;
    for (const SimpleSelector& simple : selector.compounds[k].simples) {
      if (simple.kind == SimpleSelector::Kind::Id) {
        id = &simple.name.str();
        break;
      }
    }
  }
  if (!id) return false;
  dom::Node* top = self;
  while (top->parentNode) top = top->parentNode;
  if (!top->IsDocument()) return false;
  const std::vector<dom::Element*>* found = dom::ElementsById(static_cast<dom::Document*>(top), *id);
  if (!found) return true;  // (none: nothing matches)
  for (dom::Element* element : *found) {
    if (element == self || element->Contains(self)) return false;
    if (self != top && !self->Contains(element)) continue;
    if (!roots.empty() && roots.back()->Contains(element)) continue;  // (an element with the id in another: its subtree is walked with that one's)
    roots.push_back(element);
  }
  return true;
}

MatchContext ContextFor(const dom::Node* node, const dom::Element* scope) {
  MatchContext context;
  context.scope = scope;
  const dom::Document* document = node->IsDocument() ? static_cast<const dom::Document*>(node) : node->nodeDocument;
  context.quirks = document && document->mode == dom::Document::Mode::Quirks;
  return context;
}

Value QuerySelector(Context& ctx, Value t, qe::Args args, Value) {
  dom::Node* self = dom::ThisNode(ctx, t);
  if (!self) return qe::Undefined();
  const auto list = ParseArgument(ctx, args, "querySelector");
  if (!list) return qe::Undefined();
  const MatchContext context = ContextFor(self, dom::AsElement(self));
  if (const std::string* id = OnlyId(*list)) {
    std::vector<dom::Element*> found;
    if (ElementsWithId(self, *id, context.quirks, found)) return found.empty() ? qe::Null() : qe::FromObject(found.front());
  }
  if (const std::string* name = OnlyClass(*list); name && !context.quirks) {
    dom::Element* first = nullptr;
    EachWithClass(self, *name, [&](dom::Element* element) {
      first = element;
      return false;
    });
    return first ? qe::FromObject(first) : qe::Null();
  }
  std::vector<dom::Element*> roots;
  if (IdScopedRoots(self, *list, context.quirks, roots)) {
    for (dom::Element* root : roots) {
      for (dom::Node* node = root->NextInTree(root); node; node = node->NextInTree(root)) {
        dom::Element* element = dom::AsElement(node);
        if (element && MatchesAny(*list, element, context)) return qe::FromObject(element);
      }
    }
    return qe::Null();
  }
  for (dom::Node* node = self->NextInTree(self); node; node = node->NextInTree(self)) {
    dom::Element* element = dom::AsElement(node);
    if (element && MatchesAny(*list, element, context)) return qe::FromObject(element);
  }
  return qe::Null();
}

Value QuerySelectorAll(Context& ctx, Value t, qe::Args args, Value) {
  dom::Node* self = dom::ThisNode(ctx, t);
  if (!self) return qe::Undefined();
  const auto list = ParseArgument(ctx, args, "querySelectorAll");
  if (!list) return qe::Undefined();
  const MatchContext context = ContextFor(self, dom::AsElement(self));
  std::vector<dom::Node*> found;
  if (const std::string* id = OnlyId(*list)) {
    std::vector<dom::Element*> elements;
    if (ElementsWithId(self, *id, context.quirks, elements)) {
      found.assign(elements.begin(), elements.end());
      return qe::FromObject(dom::NewStaticNodeList(ctx, std::move(found)));
    }
  }
  if (const std::string* name = OnlyClass(*list); name && !context.quirks) {
    static const bool off = std::getenv("SOLAR_NO_CLASS_FOUND") != nullptr;
    static const bool check = std::getenv("SOLAR_CLASS_FOUND_CHECK") != nullptr;
    const bool keep = !off && self->IsDocument() && !dom::InCommittedView();
    const dom::Document* document = keep ? static_cast<const dom::Document*>(self) : nullptr;
    if (keep) {
      if (const std::vector<dom::Element*>* kept = KeptWithClass(document, *name)) {
        found.assign(kept->begin(), kept->end());
        if (!check) return qe::FromObject(dom::NewStaticNodeList(ctx, std::move(found)));
        std::vector<dom::Node*> walked;
        EachWithClass(self, *name, [&](dom::Element* element) {
          walked.push_back(element);
          return true;
        });
        if (walked != found) {
          std::fprintf(stderr, "SOLAR_CLASS_FOUND_CHECK: .%s kept %zu, walked %zu\n", name->c_str(), found.size(), walked.size());
          std::abort();
        }
        return qe::FromObject(dom::NewStaticNodeList(ctx, std::move(found)));
      }
    }
    const uint64_t links = dom::LinkVersion(), classes = dom::ClassChangeCount();
    EachWithClass(self, *name, [&](dom::Element* element) {
      found.push_back(element);
      return true;
    });
    if (keep) KeepWithClass(document, *name, found, links, classes);
    return qe::FromObject(dom::NewStaticNodeList(ctx, std::move(found)));
  }
  std::vector<dom::Element*> roots;
  if (IdScopedRoots(self, *list, context.quirks, roots)) {
    for (dom::Element* root : roots) {
      for (dom::Node* node = root->NextInTree(root); node; node = node->NextInTree(root)) {
        dom::Element* element = dom::AsElement(node);
        if (element && MatchesAny(*list, element, context)) found.push_back(element);
      }
    }
    return qe::FromObject(dom::NewStaticNodeList(ctx, std::move(found)));
  }
  for (dom::Node* node = self->NextInTree(self); node; node = node->NextInTree(self)) {
    dom::Element* element = dom::AsElement(node);
    if (element && MatchesAny(*list, element, context)) found.push_back(element);
  }
  return qe::FromObject(dom::NewStaticNodeList(ctx, std::move(found)));
}

Value Matches(Context& ctx, Value t, qe::Args args, Value) {
  dom::Element* self = dom::ThisElement(ctx, t);
  if (!self) return qe::Undefined();
  const auto list = ParseArgument(ctx, args, "matches");
  if (!list) return qe::Undefined();
  return qe::FromBool(MatchesAny(*list, self, ContextFor(self, self)));
}

Value Closest(Context& ctx, Value t, qe::Args args, Value) {
  dom::Element* self = dom::ThisElement(ctx, t);
  if (!self) return qe::Undefined();
  const auto list = ParseArgument(ctx, args, "closest");
  if (!list) return qe::Undefined();
  const MatchContext context = ContextFor(self, self);
  for (dom::Node* node = self; node; node = node->parentNode) {
    dom::Element* element = dom::AsElement(node);
    if (element && MatchesAny(*list, element, context)) return qe::FromObject(element);
  }
  return qe::Null();
}

Value Escape(Context& ctx, Value, qe::Args args, Value) {
  if (args.empty()) {
    qe::ThrowTypeError(ctx, "Failed to execute 'escape' on 'CSS': 1 argument required, but only 0 present.");
    return qe::Undefined();
  }
  const std::string text = qe::ToWtf8(ctx, args[0]);
  if (qe::HasException(ctx)) return qe::Undefined();
  return qe::FromWtf8(ctx, EscapeIdentifier(text));
}

template <typename Host>
void Install(Host& host) {
  Context& ctx = host.GetContext();
  DefineCssomClasses(ctx);
  for (dom::Interface interface : {dom::Interface::Element, dom::Interface::Document, dom::Interface::DocumentFragment}) {
    Object* prototype = dom::InterfacePrototype(ctx, interface);
    qe::DefineMethod(prototype, "querySelector", QuerySelector, 1);
    qe::DefineMethod(prototype, "querySelectorAll", QuerySelectorAll, 1);
  }
  Object* element = dom::InterfacePrototype(ctx, dom::Interface::Element);
  qe::DefineMethod(element, "matches", Matches, 1);
  qe::DefineMethod(element, "webkitMatchesSelector", Matches, 1);
  qe::DefineMethod(element, "closest", Closest, 1);
  // The CSS namespace object: an object with static operations and no constructor.
  web::EvaluateBuiltinScript(host, "globalThis.CSS = Object.create(Object.prototype); Object.defineProperty(CSS, Symbol.toStringTag, { value: 'CSS', configurable: true });", "css-namespace.js");
  qe::DefineGlobalFunction(ctx, "__solarCssEscape", Escape, 1);
  InstallCssSupports(ctx);
  web::EvaluateBuiltinScript(host, "for (const name of ['CSSRuleList', 'StyleSheetList', 'MediaList', 'CSSStyleDeclaration']) Object.defineProperty(globalThis[name].prototype, Symbol.iterator, { value: Array.prototype[Symbol.iterator], writable: true, configurable: true });", "css-iterators.js");
  web::EvaluateBuiltinScript(host, "Object.defineProperty(CSS, 'supports', { value: __solarCssSupports, writable: true, enumerable: true, configurable: true }); delete globalThis.__solarCssSupports; Object.defineProperty(CSS, 'registerProperty', { value: __solarCssRegisterProperty, writable: true, enumerable: true, configurable: true }); delete globalThis.__solarCssRegisterProperty;", "css-functions.js");
  // adoptedStyleSheets is an observable array: the engine's array behind a proxy that checks what goes in.
  web::EvaluateBuiltinScript(host, R"JS((function () {
    const validate = globalThis.__solarAdoptValidate, changed = globalThis.__solarAdoptChanged;
    delete globalThis.__solarAdoptValidate;
    delete globalThis.__solarAdoptChanged;
    const backings = new WeakMap();
    const isIndex = (key) => typeof key === 'string' && /^(?:0|[1-9][0-9]*)$/.test(key) && Number(key) < 4294967295;
    const hide = (name, value) => Object.defineProperty(globalThis, name, { value, writable: true, configurable: true });
    hide('__solarMakeAdopted', function (owner) {
      const backing = [];
      const proxy = new Proxy(backing, {
        set(target, key, value) {
          if (isIndex(key)) {
            validate(owner, value);
            Reflect.defineProperty(target, key, { value, writable: true, enumerable: true, configurable: true });
          } else {
            Reflect.set(target, key, value, target);
          }
          changed();
          return true;
        },
        defineProperty(target, key, descriptor) {
          if (Object.hasOwn(descriptor, 'get') || Object.hasOwn(descriptor, 'set')) throw new TypeError("Failed to define property on 'adoptedStyleSheets': accessors are not allowed");
          if (isIndex(key) && Object.hasOwn(descriptor, 'value')) validate(owner, descriptor.value);
          const result = Reflect.defineProperty(target, key, descriptor);
          changed();
          return result;
        },
        deleteProperty(target, key) {
          const result = Reflect.deleteProperty(target, key);
          changed();
          return result;
        },
      });
      backings.set(proxy, backing);
      return proxy;
    });
    hide('__solarReplaceAdopted', function (proxy, items) {
      const backing = backings.get(proxy);
      backing.length = 0;
      for (let i = 0; i < items.length; ++i) Reflect.defineProperty(backing, String(i), { value: items[i], writable: true, enumerable: true, configurable: true });
    });
  })();)JS", "css-adopted-sheets.js");
  web::EvaluateBuiltinScript(host, "Object.defineProperty(CSS, 'escape', { value: __solarCssEscape, writable: true, enumerable: true, configurable: true }); delete globalThis.__solarCssEscape;", "css-escape.js");
}

}  // namespace

void InstallSelectorApis(Quanta::Embed::Realm& realm) { Install(realm); }
void InstallSelectorApis(Quanta::Embed::Runtime& runtime) { Install(runtime); }

}  // namespace solar::css
