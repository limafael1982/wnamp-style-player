#pragma once
// Reads the tags of playlist files on a background thread, so adding a big folder never blocks the UI.
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio/ITagReader.h"

class TagLoader {
public:
    struct Result {
        std::wstring path;
        FileTags tags;
    };

    // `ready` is called on the worker thread when results are waiting for take().
    explicit TagLoader(std::function<void()> ready);
    ~TagLoader();
    TagLoader(const TagLoader&) = delete;
    TagLoader& operator=(const TagLoader&) = delete;

    void request(const std::wstring& path);
    std::vector<Result> take();

private:
    void run();

    std::function<void()> ready_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::wstring> queue_;  // guarded by mutex_
    std::vector<Result> done_;        // guarded by mutex_
    bool stop_ = false;               // guarded by mutex_
    std::thread worker_;              // started by the first request()
};
