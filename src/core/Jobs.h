#pragma once

#include <cstddef>
#include <functional>

// One set of threads for all work that can be split up: together with the calling thread, one per CPU core.
namespace jobs {

// How many threads work on a parallelFor at most, including the caller.
int threads();

// Calls body(begin, end) for consecutive pieces of [0, count) with at most `grain` items each, on all cores, and returns
// when all are done. A piece always starts at a multiple of `grain`. Small amounts run directly on the calling thread.
// May be nested. The first exception is passed on; pieces that were not started by then are skipped.
void parallelFor(size_t count, size_t grain, const std::function<void(size_t begin, size_t end)>& body);

}  // namespace jobs
