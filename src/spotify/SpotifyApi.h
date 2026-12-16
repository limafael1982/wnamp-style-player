#pragma once
#include <string>
#include <vector>

namespace spotify {

struct Track {
    std::wstring uri;  // "spotify:track:<id>", what the audio engine plays
    std::wstring title, artist, album;
    int durationMs = 0;
    int trackNumber = 0;      // 0 = unknown
    std::wstring imageUrl;    // album cover (largest size Spotify lists)
};

struct PlaylistInfo {
    std::wstring id, name, owner;
    int trackCount = -1;  // -1 = Spotify did not say
};

// Development-mode Spotify apps get at most 10 results per request (Feb 2026 API change), so
// results are paged with `offset`.
constexpr int kSearchPageSize = 10;

// Blocking: call from a worker thread. `accessToken` comes from Auth::freshToken().
// On failure returns false with a user-readable `error`.
bool searchTracks(const std::wstring& accessToken, const std::wstring& query, int offset,
                  std::vector<Track>& out, bool& hasMore, std::wstring& error);

// One track by id, as Spotify lists it for the account's country: if the id was relinked, `out.uri` is the
// playable replacement. False (with `error`) when the track cannot be played in that country.
bool trackById(const std::wstring& accessToken, const std::wstring& id, Track& out, std::wstring& error);

// Playlists. `consumed` is how many raw entries the page held (Spotify may return null or
// unplayable entries that are skipped), so the caller pages with offset += consumed.
// Searches public playlists.
bool searchPlaylists(const std::wstring& accessToken, const std::wstring& query, int offset,
                     std::vector<PlaylistInfo>& out, bool& hasMore, int& consumed, std::wstring& error);
// The logged-in user's own and followed playlists (needs the playlist-read-private scope).
bool myPlaylists(const std::wstring& accessToken, int offset, std::vector<PlaylistInfo>& out, bool& hasMore,
                 int& consumed, std::wstring& error);
// Tracks of one playlist (episodes and local files are skipped).
bool playlistTracks(const std::wstring& accessToken, const std::wstring& playlistId, int offset,
                    std::vector<Track>& out, bool& hasMore, int& consumed, std::wstring& error);

constexpr int kListPageSize = 50;

}  // namespace spotify
