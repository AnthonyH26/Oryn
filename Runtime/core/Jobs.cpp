#include "core/Jobs.h"

#include "core/Profile.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace {

struct Loop {
    const std::function<void(size_t, size_t)>* body = nullptr;  // valid while there are pieces left
    size_t                                     count = 0, grain = 1, pieces = 0;
    std::atomic<size_t>                        next{0};

    std::mutex              mutex;
    std::condition_variable finished;
    size_t                  done = 0;
    std::exception_ptr      error;
    std::atomic<bool>       failed{false};

    bool exhausted() const { return next.load(std::memory_order_relaxed) >= pieces; }

    void work() {
        PROFILE("Work");
        size_t mine = 0;
        for (size_t i; (i = next.fetch_add(1)) < pieces; ++mine) {
            if (failed) continue;
            try {
                (*body)(i * grain, std::min(count, (i + 1) * grain));
            } catch (...) {
                std::lock_guard lock(mutex);
                if (!error) error = std::current_exception();
                failed = true;
            }
        }
        if (mine == 0) return;
        std::lock_guard lock(mutex);
        done += mine;
        if (done == pieces) finished.notify_all();
    }
};

class Pool {
public:
    Pool() {
        const unsigned cores = std::max(std::thread::hardware_concurrency(), 1u);
        for (unsigned i = 1; i < cores; ++i) threads_.emplace_back([this] { run(); });
    }
    ~Pool() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        for (std::thread& t : threads_) t.join();
    }

    size_t workers() const { return threads_.size(); }

    void add(const std::shared_ptr<Loop>& loop) {
        {
            std::lock_guard lock(mutex_);
            loops_.push_back(loop);
        }
        if (loop->pieces > threads_.size()) wake_.notify_all();
        else for (size_t i = 1; i < loop->pieces; ++i) wake_.notify_one();
    }

private:
    void run() {
        PROFILE_THREAD("Worker");
        std::unique_lock lock(mutex_);
        while (true) {
            while (!loops_.empty() && loops_.front()->exhausted()) loops_.pop_front();
            const auto it = std::find_if(loops_.begin(), loops_.end(), [](const auto& l) { return !l->exhausted(); });
            if (it != loops_.end()) {
                const std::shared_ptr<Loop> loop = *it;
                lock.unlock();
                loop->work();
                lock.lock();
                continue;
            }
            if (stop_) return;
            wake_.wait(lock);
        }
    }

    std::mutex                        mutex_;
    std::condition_variable           wake_;
    std::deque<std::shared_ptr<Loop>> loops_;
    std::vector<std::thread>          threads_;
    bool                              stop_ = false;
};

Pool& pool() {
    static Pool p;
    return p;
}

}  // namespace

int jobs::threads() { return static_cast<int>(pool().workers()) + 1; }

void jobs::parallelFor(size_t count, size_t grain, const std::function<void(size_t, size_t)>& body) {
    if (count == 0) return;
    grain = std::max<size_t>(grain, 1);
    const size_t pieces = (count + grain - 1) / grain;
    if (pieces == 1 || pool().workers() == 0) {
        for (size_t i = 0; i < pieces; ++i) body(i * grain, std::min(count, (i + 1) * grain));
        return;
    }
    const auto loop = std::make_shared<Loop>();
    loop->body      = &body;
    loop->count     = count;
    loop->grain     = grain;
    loop->pieces    = pieces;
    pool().add(loop);
    loop->work();  // so that this finishes even if all other threads are busy
    std::unique_lock lock(loop->mutex);
    loop->finished.wait(lock, [&] { return loop->done == loop->pieces; });
    if (loop->error) std::rethrow_exception(loop->error);
}
