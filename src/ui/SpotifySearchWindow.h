#pragma once
#include <windows.h>

#include <functional>
#include <string>
#include <vector>

#include "spotify/SpotifyApi.h"

// Modeless "Spotify" window: a search box, a list of matching tracks and a Play button
// (double-click / Enter also play). Like RadioMenu and SettingsWindow it knows nothing about
// playback or Spotify login: everything goes through the supplied callbacks.
class SpotifySearchWindow {
public:
    struct SearchResult {
        bool ok = false;
        std::wstring error;  // shown in the status line when !ok
        std::vector<spotify::Track> tracks;
        bool hasMore = false;
    };
    using SearchDone = std::function<void(SearchResult)>;  // must be called on the UI thread

    struct Callbacks {
        // Starts an asynchronous search; `done` is called later on the UI thread.
        std::function<void(const std::wstring& query, int offset, SearchDone done)> search;
        // The user chose a track to play.
        std::function<void(const spotify::Track&)> play;
    };

    // Opens the window, or brings an already-open one to the front.
    static void show(HWND owner, HINSTANCE hinst, Callbacks callbacks);
};
