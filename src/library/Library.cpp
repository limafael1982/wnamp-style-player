#include "library/Library.h"

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <unordered_set>

#include "audio/ITagReader.h"
#include "library/Utf.h"

namespace library {

namespace {
namespace fs = std::filesystem;

constexpr int kBatchSize = 100;  // files per transaction; the UI sees results after each batch

std::wstring lowerExt(const fs::path& p) {
    std::wstring ext = p.extension().wstring();
    for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
    return ext;
}

// Fills the row from the tags; anything missing falls back to the file name ("Artist - Title").
SongRow makeRow(const std::wstring& path, const std::string& directory, const FileTags& t, bool tagsRead,
                int64_t mtime, int64_t size) {
    SongRow s;
    s.path = toUtf8(path);
    s.directory = directory;
    s.title = toUtf8(t.title);
    s.artist = toUtf8(t.artist);
    s.albumArtist = toUtf8(t.albumArtist);
    s.album = toUtf8(t.album);
    s.genre = toUtf8(t.genre);
    s.track = t.track;
    s.disc = t.disc;
    s.year = t.year;
    s.lengthSec = int(t.durationSec + 0.5);
    s.bitrateKbps = t.bitrateKbps;
    s.fileSize = size;
    s.mtime = mtime;
    if (s.title.empty()) {
        std::wstring stem = fs::path(path).stem().wstring();
        const size_t dash = stem.find(L" - ");
        if (!tagsRead && s.artist.empty() && dash != std::wstring::npos && dash > 0) {
            s.artist = toUtf8(stem.substr(0, dash));
            stem = stem.substr(dash + 3);
        }
        s.title = toUtf8(stem);
    }
    return s;
}
}  // namespace

Library::Library(std::wstring dbPath, std::vector<std::wstring> extensions)
    : dbPath_(std::move(dbPath)), extensions_(std::move(extensions)) {
    std::string err;
    ok_ = db_.open(toUtf8(dbPath_), err);
    if (!ok_) {
        error_ = fromUtf8(err);
        return;
    }
    lastScanTick_ = GetTickCount64();
    watchDirs_ = directories();
    wakeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (wakeEvent_) watcher_ = std::thread([this] { watchThread(); });
}

Library::~Library() {
    watchStop_ = true;  // stop the watcher first: it calls rescan()
    if (wakeEvent_) SetEvent(wakeEvent_);
    if (watcher_.joinable()) watcher_.join();
    if (wakeEvent_) CloseHandle(wakeEvent_);
    stop_ = true;
    notify_ = nullptr;
    if (worker_.joinable()) worker_.join();
}

std::vector<std::wstring> Library::directories() {
    std::vector<std::wstring> out;
    if (!ok_) return out;
    for (const std::string& d : db_.directories()) out.push_back(fromUtf8(d));
    return out;
}

void Library::setDirectories(const std::vector<std::wstring>& dirs, bool scan) {
    if (!ok_) return;
    std::vector<std::string> utf8;
    std::vector<std::wstring> clean;
    for (const std::wstring& d : dirs)
        if (!d.empty()) {
            utf8.push_back(toUtf8(d));
            clean.push_back(d);
        }
    db_.setDirectories(utf8);
    {
        std::lock_guard<std::mutex> lock(watchMutex_);
        watchDirs_ = clean;
    }
    watchDirty_ = true;
    if (wakeEvent_) SetEvent(wakeEvent_);
    if (!scan) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (running_) interrupt_ = true;  // the running scan walks a stale folder list: abort it and start over
    }
    rescan();
}

void Library::setMonitoring(bool on) {
    monitor_ = on;
    watchDirty_ = true;
    if (wakeEvent_) SetEvent(wakeEvent_);
}

void Library::rescan(bool full) {
    if (!ok_) return;
    if (full) forceFull_ = true;  // picked up by the next scan that starts
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_) {
        again_ = true;
        return;
    }
    if (worker_.joinable()) worker_.join();  // a finished thread from the previous scan
    stop_ = false;
    interrupt_ = false;
    running_ = true;
    scanned_ = 0;
    worker_ = std::thread([this] { scanThread(); });
}

void Library::notify(bool scanning) {
    if (HWND h = notify_.load()) PostMessageW(h, WM_LIBRARY_CHANGED, scanning ? 1 : 0, LPARAM(scanned_.load()));
}

void Library::scanThread() {
    for (;;) {
        scanOnce();
        std::lock_guard<std::mutex> lock(mutex_);
        interrupt_ = false;
        if (again_ && !stop_) {
            again_ = false;
            scanned_ = 0;
            continue;
        }
        again_ = false;
        running_ = false;
        break;
    }
    notify(false);
}

void Library::scanOnce() {
    LibraryDb db;  // the scanner's own connection
    std::string err;
    if (!db.open(toUtf8(dbPath_), err)) return;

    const std::vector<std::string> dirs = db.directories();
    const std::set<std::string> dirSet(dirs.begin(), dirs.end());
    const std::map<std::string, FileStamp> known = db.fileStamps();
    std::unordered_set<std::string> seen;
    std::set<std::string> completeDirs;  // folders that were walked without errors
    std::unique_ptr<ITagReader> reader;   // created on the first new file
    const bool full = forceFull_.exchange(false);  // "Full rescan": ignore the stored size/mtime
    lastScanTick_ = GetTickCount64();

    // Tag reading is slow, so rows are collected first and written in short transactions: the UI's
    // connection (and a folder change made while scanning) never waits long for the write lock.
    std::vector<SongRow> batch;
    auto flush = [&] {
        if (batch.empty()) return;
        db.begin();
        for (const SongRow& row : batch) db.upsertSong(row);
        db.commit();
        batch.clear();
        notify(true);
    };
    auto aborted = [this] { return stop_.load() || interrupt_.load(); };

    for (const std::string& dir : dirs) {
        std::error_code ec;
        const fs::path root = fromUtf8(dir);
        if (!fs::is_directory(root, ec)) continue;  // e.g. an unplugged drive: keep what we know about it

        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (aborted()) return;  // (rows still in `batch` belong to a stale scan: drop them)
            std::error_code fec;
            if (!it->is_regular_file(fec)) continue;
            const fs::path& p = it->path();
            if (std::find(extensions_.begin(), extensions_.end(), lowerExt(p)) == extensions_.end()) continue;

            const std::string pathUtf8 = toUtf8(p.wstring());
            seen.insert(pathUtf8);
            ++scanned_;

            const int64_t size = int64_t(it->file_size(fec));
            const auto ftime = it->last_write_time(fec);
            if (fec) continue;
            const int64_t mtime =
                std::chrono::duration_cast<std::chrono::seconds>(ftime.time_since_epoch()).count();

            const auto stamp = known.find(pathUtf8);
            if (!full && stamp != known.end() && stamp->second.mtime == mtime && stamp->second.size == size &&
                stamp->second.directory == dir)
                continue;  // unchanged since the last scan

            if (!reader) reader = createTagReader();
            FileTags tags;
            const bool tagsRead = reader->read(p.wstring(), tags);
            batch.push_back(makeRow(p.wstring(), dir, tags, tagsRead, mtime, size));
            if (int(batch.size()) >= kBatchSize) flush();
        }
        if (!ec) completeDirs.insert(dir);
    }
    if (aborted()) return;
    flush();

    // Forget files that vanished from folders we could read completely, and leftovers of folders
    // that are no longer part of the library.
    db.begin();
    for (const auto& [path, stamp] : known) {
        const bool orphan = !dirSet.count(stamp.directory);
        if (orphan || (!seen.count(path) && completeDirs.count(stamp.directory))) db.removeSong(path);
    }
    db.commit();
}

// Watches the library folders (Windows change notifications, like Strawberry's FileSystemWatcherWin)
// and rescans incrementally once things have been quiet for 2 s; also rescans once a day.
void Library::watchThread() {
    constexpr DWORD kFlags = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                             FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;
    constexpr ULONGLONG kQuietMs = 2000;                    // Strawberry's rescan timer is 2 s
    constexpr ULONGLONG kPeriodicMs = 24ull * 3600 * 1000;  // and it checks once every 24 h

    std::vector<HANDLE> handles;
    auto closeAll = [&] {
        for (HANDLE h : handles) FindCloseChangeNotification(h);
        handles.clear();
    };
    auto openAll = [&] {
        closeAll();
        if (!monitor_) return;
        std::vector<std::wstring> dirs;
        {
            std::lock_guard<std::mutex> lock(watchMutex_);
            dirs = watchDirs_;
        }
        for (const std::wstring& dir : dirs) {
            if (handles.size() + 1 >= MAXIMUM_WAIT_OBJECTS) break;  // one slot is the wake-up event
            HANDLE h = FindFirstChangeNotificationW(dir.c_str(), TRUE, kFlags);  // TRUE: whole subtree
            if (h != INVALID_HANDLE_VALUE) handles.push_back(h);
        }
    };

    openAll();
    bool pending = false;  // a change was seen and the quiet period has not elapsed yet
    ULONGLONG lastChange = 0;
    while (!watchStop_) {
        HANDLE objs[MAXIMUM_WAIT_OBJECTS];
        DWORD n = 0;
        objs[n++] = wakeEvent_;
        for (HANDLE h : handles) objs[n++] = h;

        const DWORD r = WaitForMultipleObjects(n, objs, FALSE, pending ? 500 : 60 * 1000);
        if (watchStop_) break;
        if (r == WAIT_OBJECT_0) {  // woken: folder list or monitoring changed
            if (watchDirty_.exchange(false)) openAll();
            continue;
        }
        if (r > WAIT_OBJECT_0 && r < WAIT_OBJECT_0 + n) {  // something changed in a watched folder
            FindNextChangeNotification(objs[r - WAIT_OBJECT_0]);
            pending = true;
            lastChange = GetTickCount64();
            continue;
        }
        if (r == WAIT_FAILED) {  // a handle went bad (folder deleted/unmounted): start over
            openAll();
            Sleep(1000);
            continue;
        }
        // Timed out: see whether a rescan is due.
        const ULONGLONG now = GetTickCount64();
        if (!monitor_) {
            pending = false;
        } else if (pending && now - lastChange >= kQuietMs) {
            pending = false;
            rescan();
        } else if (!pending && now - lastScanTick_ >= kPeriodicMs) {
            rescan();
        }
    }
    closeAll();
}

}  // namespace library
