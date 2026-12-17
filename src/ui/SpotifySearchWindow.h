#pragma once
#include <windows.h>

#include <functional>
#include <string>
#include <vector>

#include "spotify/SpotifyApi.h"

// Modeless "Spotify" window with two tabs:
//  - Tracks: a search box, a list of matching tracks and a Play button (double-click / Enter also play).
//    "Append to playlist" adds the track without interrupting what is playing.
//  - Playlists: your own playlists (loaded when the tab opens) or, with a search term, public playlists.
//    Opening a playlist lists its tracks; they can be played one by one or all at once.
// Like RadioWindow and SettingsWindow it knows nothing about playback or Spotify login: everything
// goes through the supplied callbacks.
class SpotifySearchWindow {
public:
    struct SearchResult {
        bool ok = false;
        std::wstring error;  // shown in the status line when !ok
        std::vector<spotify::Track> tracks;
        bool hasMore = false;
        int consumed = 0;  // raw entries in the page (playlist tracks only); the next offset is offset + consumed
    };
    using SearchDone = std::function<void(SearchResult)>;  // must be called on the UI thread

    struct PlaylistsResult {
        bool ok = false;
        std::wstring error;
        std::vector<spotify::PlaylistInfo> playlists;
        bool hasMore = false;
        int consumed = 0;
    };
    using PlaylistsDone = std::function<void(PlaylistsResult)>;  // must be called on the UI thread

    struct Callbacks {
        // Starts an asynchronous track search; `done` is called later on the UI thread.
        std::function<void(const std::wstring& query, int offset, SearchDone done)> search;
        // The user chose a track to play.
        std::function<void(const spotify::Track&)> play;
        // Add a track to the end of the playlist; it only starts if nothing is playing.
        std::function<void(const spotify::Track&)> append;
        // Empty query = the user's own playlists, otherwise a public playlist search.
        std::function<void(const std::wstring& query, int offset, PlaylistsDone done)> playlists;
        // One page of a playlist's tracks.
        std::function<void(const std::wstring& playlistId, int offset, SearchDone done)> playlistTracks;
        // Replace-and-play: queue all these tracks and start with the first.
        std::function<void(const std::vector<spotify::Track>&)> playAll;
    };

    // Opens the window, or brings an already-open one to the front.
    static void show(HWND owner, HINSTANCE hinst, Callbacks callbacks);
};
