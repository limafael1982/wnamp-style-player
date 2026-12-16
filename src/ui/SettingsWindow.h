#pragma once
#include <windows.h>

#include <functional>
#include <string>
#include <vector>

#include "radio/Station.h"

// Modeless preferences window: a sidebar of categories ("Skin", "Behavior",
// "Radios", "Spotify", "Library", "Google Drive") with a matching page on the right. Every control applies its change
// immediately through the supplied callbacks — there is no OK/Cancel/Apply split,
// the same immediate-effect style as the rest of the app's secondary windows
// (EqWindow, PlaylistWindow).
//
// Like RadioMenu, this class depends only on the abstractions it's given, not on
// MainWindow directly, so it knows nothing about playback, playlists, or Settings'
// on-disk format.
class SettingsWindow {
public:
    using StringGetter = std::function<std::wstring()>;
    using BoolGetter = std::function<bool()>;
    using BoolSetter = std::function<void(bool)>;
    using StationsGetter = std::function<std::vector<radio::Station>()>;
    using StationsSetter = std::function<void(const std::vector<radio::Station>&)>;
    using SkinDirsGetter = std::function<std::vector<std::wstring>()>;
    using SkinApplier = std::function<void(const std::wstring&)>;
    using SkinImporter = std::function<bool(const std::wstring& sourcePath, std::wstring& err)>;
    using StringSetter = std::function<void(const std::wstring&)>;
    // Starts the Spotify browser login. The work is asynchronous; `done` is called later on the
    // UI thread with a message to show (empty on success is fine: the status line refreshes).
    using SpotifyConnector = std::function<void(std::function<void(const std::wstring& message)> done)>;
    // Starts the Google Drive browser login, same contract as above.
    using DriveConnector = std::function<void(std::function<void(const std::wstring& message)> done)>;

    struct Callbacks {
        StringGetter currentSkinPath;  // full path of the applied skin, for display + list highlight
        SkinDirsGetter getSkinDirs;    // folders to scan for skins (Settings::skinDirs())
        SkinApplier applySkin;         // applies the chosen skin file/folder path immediately
        SkinImporter importSkin;       // copies a file picked via Browse... into the skins folder and applies it

        BoolGetter getShowTrayIcon;
        BoolSetter setShowTrayIcon;
        BoolGetter getKeepRunningInBackground;
        BoolSetter setKeepRunningInBackground;

        StationsGetter getStations;
        StationsSetter setStations;

        // Spotify page. Login is done in the browser (OAuth); the player never asks for a password.
        StringGetter getSpotifyClientId;
        StringSetter setSpotifyClientId;
        // Optional second Client ID used only for playback; empty means "use the one above".
        StringGetter getSpotifyPlaybackClientId;
        StringSetter setSpotifyPlaybackClientId;
        StringGetter getSpotifyPlaybackClientSecret;
        StringSetter setSpotifyPlaybackClientSecret;
        StringGetter getSpotifyRedirectUri;  // the URI the user must register in their Spotify app
        StringGetter getSpotifyStatus;       // "Connected as ..." / "Not connected"
        SpotifyConnector connectSpotify;
        std::function<void()> disconnectSpotify;

        // Library page: the music folders searched for songs, and how the library is kept up to date.
        std::function<std::vector<std::wstring>()> getLibraryDirs;
        std::function<void(const std::vector<std::wstring>&)> setLibraryDirs;  // stores + rescans
        BoolGetter getLibraryMonitor;          // watch the folders and update on changes
        BoolSetter setLibraryMonitor;
        BoolGetter getLibraryScanOnStartup;    // rescan the folders when the player starts
        BoolSetter setLibraryScanOnStartup;
        std::function<void(bool full)> rescanLibrary;  // false: update (new/changed files), true: re-read everything
        StringGetter getLibraryStatus;         // "1234 songs (scanning...)"

        // Google Drive page: Connect opens a small sign-in window of the user's browser.
        StringGetter getDriveStatus;  // "Connected as ..." / "Not connected."
        DriveConnector connectDrive;
        std::function<void()> cancelDriveLogin;  // the user gave up waiting for the browser
        std::function<void()> disconnectDrive;
    };

    // Opens the window (or brings an already-open one to front and refreshes its
    // displayed values). `owner` is the main window, used as the Win32 owner.
    static void show(HWND owner, HINSTANCE hinst, Callbacks callbacks);
};
