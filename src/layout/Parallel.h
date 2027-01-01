/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// Layout on more than one core: a few threads that take pieces of work the layout hands out (the cells of a table, laid out each on its own), with the
// thread that hands them out working too. SOLAR_LAYOUT_THREADS=n sets how many threads help (0: none, the layout is as it was).
#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <mutex>

namespace solar::layout {

// How many threads help, besides the one that lays out (0 when none).
int LayoutHelpers();
// Runs each(begin, end) over [0, n) in pieces of `grain`, on the helpers and on the calling thread, and returns when every piece is done. With no helper,
// or nested in another, it runs them all on the calling thread.
void ParallelFor(size_t n, size_t grain, const std::function<void(size_t begin, size_t end)>& each);
// Whether pieces of work are running on more than one thread now: what the layout keeps for all boxes alike (the fonts of the document) is then taken under a lock.
inline std::atomic<int> g_layoutParallel{0};
inline bool LayoutParallelNow() { return g_layoutParallel.load(std::memory_order_relaxed) != 0; }
// Thrown where a box laid out on another thread needs what only the page's thread may find (a font not looked for yet): its layout stops there, and it is
// laid out again on the page's thread.
struct ParallelMiss {};
// A lock for what the layout of a box writes in the tree for all (the boxes whose kept layouts disagreed), while boxes are laid out on more than one thread.
std::mutex& TreeListsLock();

}  // namespace solar::layout
