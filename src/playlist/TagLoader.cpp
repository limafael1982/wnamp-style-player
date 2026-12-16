#include "playlist/TagLoader.h"

#include <utility>

TagLoader::TagLoader(std::function<void()> ready) : ready_(std::move(ready)) {}

TagLoader::~TagLoader() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_one();
    if (worker_.joinable()) worker_.join();
}

void TagLoader::request(const std::wstring& path) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.push_back(path);
    }
    if (!worker_.joinable()) worker_ = std::thread([this] { run(); });
    wake_.notify_one();
}

std::vector<TagLoader::Result> TagLoader::take() {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(done_, {});
}

void TagLoader::run() {
    const std::unique_ptr<ITagReader> reader = createTagReader();
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        wake_.wait(lock, [this] { return stop_ || !queue_.empty(); });
        if (stop_) return;
        Result result{std::move(queue_.front()), {}};
        queue_.pop_front();
        lock.unlock();
        const bool read = reader->read(result.path, result.tags);
        lock.lock();
        if (!read) continue;  // missing or unreadable: the file name stays
        const bool first = done_.empty();
        done_.push_back(std::move(result));
        if (first) {  // one notification per batch the UI has not collected yet
            lock.unlock();
            ready_();
            lock.lock();
        }
    }
}
