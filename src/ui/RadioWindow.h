#pragma once
#include <windows.h>

#include <functional>
#include <string>
#include <vector>

#include "radio/Station.h"

// Modeless "Radio" window with two tabs: your own stations (edited in Settings > Radios) and the SomaFM
// channel list (downloaded when the tab is first opened). "Play now" (or double-click / Enter) starts the
// selected station; "Append to playlist" adds it without interrupting what is playing.
// Like SpotifySearchWindow it knows nothing about playback: it resolves the choice to a stream URL and
// hands that to the supplied callbacks.
class RadioWindow {
public:
    struct Callbacks {
        // Runs `work` off the UI thread, then `done` on the UI thread.
        std::function<void(std::function<void()> work, std::function<void()> done)> runAsync;
        // Both get a directly playable stream URL and a display title.
        std::function<void(const std::wstring& url, const std::wstring& title)> play;
        std::function<void(const std::wstring& url, const std::wstring& title)> append;
    };

    // Opens the window, or brings an already-open one to the front.
    static void show(HWND owner, HINSTANCE hinst, std::vector<radio::Station> stations, Callbacks callbacks);

    // The station list was edited: updates the window if it is open.
    static void setStations(std::vector<radio::Station> stations);
};
