#include "spotify/SpotifyApi.h"

#include <windows.h>

#include "net/Http.h"
#include "net/Json.h"
#include "spotify/Text.h"

namespace spotify {

bool searchTracks(const std::wstring& accessToken, const std::wstring& query, int offset,
                  std::vector<Track>& out, bool& hasMore, std::wstring& error) {
    out.clear();
    hasMore = false;
    if (query.empty()) { error = L"Type something to search for."; return false; }

    const std::wstring url = L"https://api.spotify.com/v1/search?type=track&limit=" +
                             std::to_wstring(kSearchPageSize) + L"&offset=" + std::to_wstring(offset) +
                             L"&market=from_token&q=" +  // only tracks playable in the account's country
                             fromUtf8(urlEncode(toUtf8(query)));
    net::HttpResponse response;
    if (!net::httpRequest(L"GET", url, L"Authorization: Bearer " + accessToken + L"\r\n", {}, response)) {
        error = L"Could not reach api.spotify.com (network?).";
        return false;
    }
    if (response.status != 200) {
        switch (response.status) {
            case 401: error = L"Spotify rejected the login. Reconnect in Settings > Spotify."; break;
            case 403:
                error = L"Spotify refused the request (HTTP 403). Check that your Spotify developer app's owner has "
                        L"Premium and that your account is listed under the app's users.";
                break;
            case 429: error = L"Spotify is rate limiting requests. Wait a moment and try again."; break;
            default: error = L"Spotify search failed (HTTP " + std::to_wstring(response.status) + L")."; break;
        }
        return false;
    }

    net::JsonValue root;
    net::JsonParser parser(response.body);
    if (!parser.parseValue(root)) { error = L"Could not read Spotify's answer."; return false; }
    const net::JsonValue* tracks = root.find("tracks");
    const net::JsonValue* items = tracks ? tracks->find("items") : nullptr;
    if (!items || items->kind != net::JsonValue::Array) { error = L"Unexpected answer from Spotify."; return false; }

    for (const net::JsonValue& item : items->items) {
        if (item.kind != net::JsonValue::Object) continue;  // the API may return null entries
        // With a market, Spotify marks tracks that cannot be played there; skip them.
        if (const net::JsonValue* playable = item.find("is_playable"); playable && playable->text == "false") continue;
        Track track;
        track.uri = fromUtf8(item.getString("uri"));
        track.title = fromUtf8(item.getString("name"));
        track.durationMs = int(item.getInt("duration_ms"));
        if (const net::JsonValue* artists = item.find("artists"); artists && artists->kind == net::JsonValue::Array) {
            for (const net::JsonValue& artist : artists->items) {
                const std::wstring name = fromUtf8(artist.getString("name"));
                if (name.empty()) continue;
                if (!track.artist.empty()) track.artist += L", ";
                track.artist += name;
            }
        }
        if (const net::JsonValue* album = item.find("album")) track.album = fromUtf8(album->getString("name"));
        if (!track.uri.empty() && !track.title.empty()) out.push_back(std::move(track));
    }
    // "total" may be absent in development mode; a full page is then the best hint that more exists.
    const long long total = tracks->getInt("total", -1);
    hasMore = total >= 0 ? (offset + int(items->items.size()) < total)
                         : int(items->items.size()) >= kSearchPageSize;
    return true;
}

}  // namespace spotify
