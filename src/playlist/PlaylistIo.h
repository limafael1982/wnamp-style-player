#pragma once
#include <string>
#include <vector>

#include "playlist/Playlist.h"

// Reads .m3u / .m3u8 / .pls / .xspf (chosen by extension; unknown extensions are tried as m3u).
// Relative entries are resolved against the playlist file's folder. Returns false if the
// file can't be read.
// Same as loadPlaylistFile, but also returns title/duration where the format carries them (.xspf:
// title as "Artist - Title", duration in seconds). Entries without a title have an empty `title`.
bool loadPlaylistEntries(const std::wstring& path, std::vector<PlaylistEntry>& outEntries);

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

// True for .m3u / .m3u8 / .pls / .xspf (by extension, case-insensitive).
bool isPlaylistFile(const std::wstring& path);

// Dialog filter pattern for the formats above: "*.m3u;*.m3u8;*.pls;*.xspf".
const wchar_t* playlistFilePatterns();

// Appends `paths` to `pl`. A playlist file in the list is replaced by its entries (with titles and
// durations where the format has them); an unreadable one is skipped. Everything else is added as is.
// Returns the number of entries appended.
size_t addPathsExpandingPlaylists(Playlist& pl, const std::vector<std::wstring>& paths);
