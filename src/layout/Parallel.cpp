/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "Parallel.h"

#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

namespace solar::layout {

namespace {

// The helpers wait for a job; a job is a function over pieces that every thread takes from one counter until none is left.
struct Pool {
  std::mutex mutex;
  std::condition_variable wake, done;
  std::vector<std::thread> threads;
  uint64_t generation = 0;
  const std::function<void(size_t, size_t)>* each = nullptr;
  size_t n = 0, grain = 1;
  std::atomic<size_t> next{0};
  size_t finished = 0;  // the helpers that have done their part of the job of this generation

  explicit Pool(int count) {
    for (int i = 0; i < count; ++i) threads.emplace_back([this] { Run(); });
  }
  // (The pool lives as long as the program: its threads are let go of with it.)
  ~Pool() {
    for (std::thread& t : threads) t.detach();
  }
  void Work() {
    for (;;) {
      const size_t begin = next.fetch_add(grain, std::memory_order_relaxed);
      if (begin >= n) return;
      (*each)(begin, std::min(n, begin + grain));
    }
  }
  void Run() {
    uint64_t seen = 0;
    for (;;) {
      {
        std::unique_lock<std::mutex> lock(mutex);
        wake.wait(lock, [&] { return generation != seen; });
        seen = generation;
      }
      Work();
      {
        std::lock_guard<std::mutex> lock(mutex);
        if (++finished == threads.size()) done.notify_all();
      }
    }
  }
};

int HelperCount() {
  static const int count = [] {
    if (const char* e = std::getenv("SOLAR_LAYOUT_THREADS")) return std::max(0, std::atoi(e));
    const unsigned cores = std::thread::hardware_concurrency();
    return cores > 1 ? static_cast<int>(std::min(3u, cores - 1)) : 0;
  }();
  return count;
}

Pool* ThePool() {
  static Pool* pool = HelperCount() > 0 ? new Pool(HelperCount()) : nullptr;
  return pool;
}

thread_local bool t_inParallel = false;

}  // namespace

int LayoutHelpers() { return HelperCount(); }

std::mutex& TreeListsLock() {
  static std::mutex lock;
  return lock;
}

void ParallelFor(size_t n, size_t grain, const std::function<void(size_t, size_t)>& each) {
  grain = std::max<size_t>(1, grain);
  Pool* pool = t_inParallel || n <= grain ? nullptr : ThePool();
  if (!pool) {
    for (size_t begin = 0; begin < n; begin += grain) each(begin, std::min(n, begin + grain));
    return;
  }
  g_layoutParallel.fetch_add(1);
  t_inParallel = true;
  {
    std::lock_guard<std::mutex> lock(pool->mutex);
    pool->each = &each;
    pool->n = n;
    pool->grain = grain;
    pool->next.store(0);
    pool->finished = 0;
    ++pool->generation;
  }
  pool->wake.notify_all();
  pool->Work();
  {
    std::unique_lock<std::mutex> lock(pool->mutex);
    // (Every helper is waited for, even one that wakes when the work is all taken: none then looks at this job's function once it is gone, or at the next job's
    // before it is set.)
    pool->done.wait(lock, [&] { return pool->finished == pool->threads.size(); });
  }
  t_inParallel = false;
  g_layoutParallel.fetch_sub(1);
}

}  // namespace solar::layout
