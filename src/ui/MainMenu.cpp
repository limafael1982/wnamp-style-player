#include "ui/MainMenu.h"

namespace mainmenu {

HMENU build(bool playlistOn, bool equalizerOn, bool alwaysOnTop) {
    HMENU m = CreatePopupMenu();
    if (!m) return nullptr;
    AppendMenuW(m, MF_STRING, kSettings, L"Settings...\tAlt+S");
    AppendMenuW(m, MF_STRING, kOpen, L"Play file...");
    AppendMenuW(m, MF_STRING, kLibrary, L"Music library...\tAlt+L");
    AppendMenuW(m, MF_STRING, kRadio, L"Radio...");
    AppendMenuW(m, MF_STRING, kSpotify, L"Spotify...");
    AppendMenuW(m, MF_STRING, kGoogleDrive, L"Google Drive...");
    AppendMenuW(m, MF_STRING, kClipUrl, L"Play stream URL from clipboard");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (playlistOn ? MF_CHECKED : 0), kPlaylist, L"Playlist Editor\tAlt+E");
    AppendMenuW(m, MF_STRING | (equalizerOn ? MF_CHECKED : 0), kEq, L"Equalizer\tAlt+G");
    AppendMenuW(m, MF_STRING | (alwaysOnTop ? MF_CHECKED : 0), kTop, L"Always on top");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, kExit, L"Exit");
    return m;
}

}  // namespace mainmenu
