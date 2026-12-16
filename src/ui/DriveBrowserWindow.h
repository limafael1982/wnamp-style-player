#pragma once
#include <windows.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "gdrive/GoogleDrive.h"

// Modeless "Google Drive" window: browse My Drive and "Shared with me" folder by folder, or search
// for songs by name, then play them or add them to the playlist.
//  - Double-click (or Enter) on a folder opens it; on a song plays it.
//  - Up goes back to the parent folder (or leaves the search results).
//  - Play / Add to playlist act on the selected songs; Add all adds every song listed.
// Only folders and audio files are shown. Drive calls run on worker threads via callbacks.runAsync.
class DriveBrowserWindow {
public:
    struct Song {
        std::wstring fileId;
        std::wstring name;  // file name as shown in Drive, e.g. "01 - Intro.flac"
    };

    struct Callbacks {
        std::shared_ptr<gdrive::GoogleDrive> drive;
        // Runs `work` on a worker thread, then `done` on the UI thread.
        std::function<void(std::function<void()> work, std::function<void()> done)> runAsync;
        std::function<void(const std::vector<Song>&)> play;  // add these to the playlist and play the first
        std::function<void(const std::vector<Song>&)> add;   // append these to the playlist
    };

    // Opens the window, or brings an already-open one to the front.
    static void show(HWND owner, HINSTANCE hinst, Callbacks callbacks);
};
