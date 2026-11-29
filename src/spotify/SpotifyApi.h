#pragma once
#include <string>
#include <vector>

namespace spotify {

struct Track {
    std::wstring uri;  // "spotify:track:<id>", what the audio engine plays
    std::wstring title, artist, album;
    int durationMs = 0;
};

// Development-mode Spotify apps get at most 10 results per request (Feb 2026 API change), so
// results are paged with `offset`.
constexpr int kSearchPageSize = 10;

// Blocking: call from a worker thread. `accessToken` comes from Auth::freshToken().
// On failure returns false with a user-readable `error`.
bool searchTracks(const std::wstring& accessToken, const std::wstring& query, int offset,
                  std::vector<Track>& out, bool& hasMore, std::wstring& error);

}  // namespace spotify
