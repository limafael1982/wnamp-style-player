#pragma once
#include <windows.h>

#include <string>
#include <vector>

#include "radio/Stations.h"

// Everything that is remembered between runs.
struct SettingsData {
    std::wstring skinPath;
    float volume = 0.8f;    // 0..1
    float balance = 0.0f;   // -1..1
    bool shuffle = false;
    bool repeat = false;
    bool shade = false;
    bool eqVisible = false;
    bool plVisible = false;
    bool eqEnabled = true;
    bool alwaysOnTop = false;
    bool hasMainPos = false;  // false: let the app pick a default position
    int mainX = 100;
    int mainY = 100;
    float eqPreamp = 0.0f;    // dB, -12..12
    float eqBands[10] = {};   // dB, -12..12
    std::wstring lastDir;     // last folder used in file dialogs

    // Folders the music library (Library window) is built from. libraryConfigured turns true once the
    // list has been stored; until then the first run seeds it with the Windows Music folder.
    std::vector<std::wstring> libraryDirs;
    bool libraryConfigured = false;
    bool libraryMonitor = true;        // watch the folders and update the library when files change
    bool libraryScanOnStartup = true;  // rescan the folders each time the player starts

    bool showTrayIcon = true;
    bool keepRunningInBackground = false;
    // Client ID of the user's own Spotify developer app (not a secret). The login itself is never
    // stored here: the refresh token lives encrypted in %APPDATA%\wnamp\spotify.dat.
    std::wstring spotifyClientId;
    // Optional second Client ID used only for playback (the token handed to spotifyaudiosrc).
    // Search keeps using spotifyClientId above. The secret is only needed when that Client ID
    // belongs to a confidential app; it is stored in settings.ini, which is never committed.
    std::wstring spotifyPlaybackClientId;
    std::wstring spotifyPlaybackClientSecret;
    // Optional replacement for the Google OAuth client (type "Desktop app") built into Wnamp, for builds
    // made without one. Only set by hand in settings.ini; empty = built-in. Google does not treat a desktop client's secret as
    // confidential; it is kept in settings.ini, which is never committed. The login itself lives
    // encrypted in %APPDATA%\wnamp\gdrive.dat.
    std::wstring googleDriveClientId;
    std::wstring googleDriveClientSecret;
    // User-editable radio station list. Seeded from the built-in defaults the first
    // time settings.ini is written; after that, whatever the user saved (add/edit/
    // remove, including an intentionally empty list) is kept as-is.
    std::vector<radio::Station> customStations = radio::builtinStations();
};

// Stored as UTF-8 "key=value" lines in %APPDATA%\wnamp\settings.ini.
class Settings {
public:
    static std::wstring configDir();                 // %APPDATA%\wnamp (created on demand)
    static std::wstring exeDir();                    // folder containing the running exe
    static std::vector<std::wstring> skinDirs();     // {exeDir\skins, configDir\Skins} that exist / could be created
    static std::wstring userSkinsDir();              // configDir\Skins: writable, where Settings' Browse... copies skins
    static std::wstring playlistPath();              // configDir\playlist.m3u8

    bool load();         // false if there is no settings file yet; unspecified keys keep their current value
    bool save() const;   // atomic (temp file + replace)

    SettingsData data;
};
