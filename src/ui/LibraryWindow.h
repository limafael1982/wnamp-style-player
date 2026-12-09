#pragma once
#include <windows.h>

#include <functional>
#include <string>
#include <vector>

#include "library/Library.h"

// Modeless "Library" window, modeled on Strawberry's Collection tab:
//  - a search box on top (filters as you type: every word must match artist, album, title, genre or file name),
//  - an Artist > Album > Song tree with a letter header per initial,
//  - double-click (or Enter) on a song adds it to the playlist; on an album/artist it adds all of its
//    (currently shown) songs,
//  - a gear button to add/remove library folders and rescan.
// It knows nothing about playback or settings: everything goes through the callbacks.
class LibraryWindow {
public:
    struct Colors {
        COLORREF background = RGB(35, 35, 35);
        COLORREF text = RGB(220, 220, 220);
    };
    struct Callbacks {
        // The user chose songs to add (double-click / Enter / context menu).
        std::function<void(const std::vector<std::wstring>& paths)> addToPlaylist;
        // The folder list was changed through the gear menu: the owner stores it and applies it to the
        // Library (Library::setDirectories). Without this callback the window applies it itself.
        std::function<void(const std::vector<std::wstring>& dirs)> directoriesChanged;
    };

    // Opens the window, or brings an already-open one to the front. `library` must outlive the window.
    static void show(HWND owner, HINSTANCE hinst, library::Library& library, Callbacks callbacks, Colors colors);
    // Closes the window if it is open (call before destroying the Library).
    static void close();
};
