#include "build/TextureCompressor.h"

#include "assets/TextureCache.h"
#include "build/PrepareAssets.h"
#include "render/TextureLibrary.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

constexpr size_t   kMostWaiting = size_t(768) << 20;   // bytes of pixels; what is beyond that has its turn when it is loaded again
constexpr uint64_t kMostOnDisk  = uint64_t(4) << 30;
constexpr int      kSmallest    = 64 * 64;  // pixels: not worth it below that

}  // namespace

struct TextureCompressor::State {
    struct Job {
        int   id, version;
        bool  srgb;
        Image image;
    };
    std::mutex               mutex;
    std::condition_variable  wake;
    std::deque<Job>          todo;
    std::vector<Job>         done;
    size_t                   bytes   = 0;  // of pixels in memory
    int                      waiting = 0;
    std::atomic<bool>        stop    = false;
    std::vector<std::thread> threads;

    void work(bool first) {
#ifdef _WIN32
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
#endif
        if (first) texturecache::tidy(kMostOnDisk);
        std::unique_lock lock(mutex);
        while (true) {
            wake.wait(lock, [&] { return stop || !todo.empty(); });
            if (stop) return;
            Job job = std::move(todo.front());
            todo.pop_front();
            lock.unlock();
            const size_t size = job.image.rgba.size();
            try {
                prepare::compress(job.image, job.srgb, &stop);
                texturecache::store(job.image.key, job.image);
            } catch (const std::exception&) {
                job.image = {};  // it stays as it is
            }
            lock.lock();
            bytes -= size;
            done.push_back(std::move(job));
        }
    }
};

TextureCompressor::TextureCompressor() : state_(std::make_unique<State>()) {
    const int threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 4, 1, 4);
    for (int i = 0; i < threads; ++i) state_->threads.emplace_back([s = state_.get(), i] { s->work(i == 0); });
    TextureLibrary::uploaded = [s = state_.get()](int id, Image&& image) {
        if (image.key.empty() || image.rgba.empty() || image.width * image.height < kSmallest) return;
        const TextureLibrary::Texture& t = TextureLibrary::get(id);
        const std::lock_guard          lock(s->mutex);
        if (s->bytes + image.rgba.size() > kMostWaiting) return;
        s->bytes += image.rgba.size();
        ++s->waiting;
        s->todo.push_back({id, t.version, t.srgb, std::move(image)});
        s->wake.notify_one();
    };
}

TextureCompressor::~TextureCompressor() {
    TextureLibrary::uploaded = nullptr;
    {
        const std::lock_guard lock(state_->mutex);
        state_->stop = true;
    }
    state_->wake.notify_all();
    for (std::thread& t : state_->threads) t.join();
}

void TextureCompressor::update() {
    std::vector<State::Job> done;
    {
        const std::lock_guard lock(state_->mutex);
        done.swap(state_->done);
        state_->waiting -= static_cast<int>(done.size());
    }
    for (State::Job& job : done) {
        const TextureLibrary::Texture& t = TextureLibrary::get(job.id);
        if (job.image.blocks.empty() || !t.loaded || t.version != job.version) continue;  // gone or changed meanwhile
        const std::string path = t.path;
        const SamplerDesc sampler = t.sampler;
        TextureLibrary::put(path, std::move(job.image), job.srgb, sampler);
    }
}

int TextureCompressor::waiting() const {
    const std::lock_guard lock(state_->mutex);
    return state_->waiting;
}
