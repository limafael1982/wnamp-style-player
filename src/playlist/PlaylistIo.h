#pragma once
#include <string>
#include <vector>

#include "playlist/Playlist.h"

// Reads .m3u / .m3u8 / .pls / .xspf (chosen by extension; unknown extensions are tried as m3u).
// Relative entries are resolved against the playlist file's folder. Returns false if the
// file can't be read.
bool loadPlaylistFile(const std::wstring& path, std::vector<std::wstring>& outPaths);

// File-dialog pattern for the playlist formats above, and a check by extension.
// Like loadPlaylistFile, but keeps what the file says about each entry (title, artist, album, duration,
// track number, cover). Local files come back without a title: it is read from their tags.
bool loadPlaylistEntries(const std::wstring& path, std::vector<PlaylistEntry>& out);

inline constexpr const wchar_t* kPlaylistFilterPatterns = L"*.m3u;*.m3u8;*.pls;*.xspf";
bool isPlaylistFile(const std::wstring& path);

// Writes .pls or .xspf if the extension says so, otherwise .m3u8 (UTF-8, with #EXTINF when the
// duration is known). Returns false on I/O failure.
bool savePlaylistFile(const std::wstring& path, const Playlist& pl);
