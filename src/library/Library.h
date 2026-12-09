#pragma once
// The music library: a SQLite database (LibraryDb) plus a background scanner that keeps it in sync
// with the library folders - the Wnamp counterpart of Strawberry's collection + collection watcher.
//
// The scanner is incremental: files whose size/mtime did not change are skipped, new/changed files
// are tag-read and upserted, files that vanished from a folder that is still reachable are removed.
#include <windows.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "library/LibraryDb.h"

namespace library {

// Posted to the notify window while the scanner works and when it finishes.
// wParam: 1 = still scanning, 0 = finished. lParam: files scanned so far.
constexpr UINT WM_LIBRARY_CHANGED = WM_APP + 4;

class Library {
public:
    // `extensions`: lower-case, with leading dot (IEngine::supportedExtensions()).
    Library(std::wstring dbPath, std::vector<std::wstring> extensions);
    ~Library();
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;

    bool ok() const { return ok_; }
    const std::wstring& error() const { return error_; }

    // Read access for the UI thread (its own connection; the scanner writes through another one).
    LibraryDb& db() { return db_; }

    std::vector<std::wstring> directories();
    // Replaces the library folders. `scan`: also start a background scan (the startup path passes
    // false when "scan on startup" is off).
    void setDirectories(const std::vector<std::wstring>& dirs, bool scan = true);
    // Starts a background scan (or schedules another one if a scan is running). Incremental by
    // default: only new/changed files are read. `full` re-reads every file ("Full rescan").
    void rescan(bool full = false);

    // Like Strawberry's "monitor the collection for changes": while on, the library folders are
    // watched with Windows change notifications; 2 s after the last change the folders are rescanned
    // incrementally. Independently of changes it also rescans once a day.
    void setMonitoring(bool on);

    bool scanning() const { return running_; }
    int scannedFiles() const { return scanned_; }

    // Where WM_LIBRARY_CHANGED goes (nullptr: nobody listens).
    void setNotifyWindow(HWND hwnd) { notify_ = hwnd; }

private:
    void scanThread();
    void scanOnce();
    void watchThread();
    void notify(bool scanning);

    std::wstring dbPath_;
    std::vector<std::wstring> extensions_;
    LibraryDb db_;
    bool ok_ = false;
    std::wstring error_;

    std::mutex mutex_;
    std::thread worker_;
    std::atomic<bool> running_{false};  // written under mutex_
    bool again_ = false;                // another scan was requested while one was running (mutex_)
    std::atomic<bool> stop_{false};       // shutting down
    std::atomic<bool> interrupt_{false};  // abort the running scan (folder list changed)
    std::atomic<int> scanned_{0};
    std::atomic<HWND> notify_{nullptr};

    // Folder watcher (see setMonitoring).
    std::thread watcher_;
    HANDLE wakeEvent_ = nullptr;           // auto-reset: stop / folder list changed / monitoring toggled
    std::atomic<bool> watchStop_{false};
    std::atomic<bool> watchDirty_{false};  // rebuild the watch handles
    std::atomic<bool> monitor_{false};
    std::mutex watchMutex_;
    std::vector<std::wstring> watchDirs_;  // guarded by watchMutex_
    std::atomic<ULONGLONG> lastScanTick_{0};
    std::atomic<bool> forceFull_{false};
};

}  // namespace library
