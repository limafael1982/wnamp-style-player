#pragma once
#include <windows.h>

// The player's main popup menu. Kept apart from MainWindow so it can be unit tested without a window:
// MainWindow shows it and acts on the command that was picked.
namespace mainmenu {

enum Command : UINT { kSettings = 1, kOpen, kLibrary, kRadio, kSpotify, kGoogleDrive, kClipUrl, kPlaylist, kEq, kTop, kExit };

// A new popup menu with the check marks set from the arguments. The caller destroys it (DestroyMenu).
HMENU build(bool playlistOn, bool equalizerOn, bool alwaysOnTop);

}  // namespace mainmenu
