#include "spotify/SpotifyApi.h"

#include <windows.h>

#include "net/Http.h"
#include "net/Json.h"
#include "spotify/Text.h"

namespace spotify {

namespace {

// GET + status mapping + JSON parse. `forbidden` is the message for HTTP 403 (it depends on the call).
bool getJson(const std::wstring& token, const std::wstring& url, const wchar_t* forbidden, net::JsonValue& root,
             int& status, std::wstring& error) {
    net::HttpResponse response;
    status = 0;
    if (!net::httpRequest(L"GET", url, L"Authorization: Bearer " + token + L"\r\n", {}, response)) {
        error = L"Could not reach api.spotify.com (network?).";
        return false;
    }
    status = response.status;
    if (response.status != 200) {
        switch (response.status) {
            case 401: error = L"Spotify rejected the login. Reconnect in Settings > Spotify."; break;
            case 403: error = forbidden; break;
            case 429: error = L"Spotify is rate limiting requests. Wait a moment and try again."; break;
            default: error = L"Spotify request failed (HTTP " + std::to_wstring(response.status) + L")."; break;
        }
        return false;
    }
    net::JsonParser parser(response.body);
    if (!parser.parseValue(root)) { error = L"Could not read Spotify's answer."; return false; }
    return true;
}

const wchar_t* kForbiddenGeneric =
    L"Spotify refused the request (HTTP 403). Check that your Spotify developer app's owner has "
    L"Premium and that your account is listed under the app's users.";
const wchar_t* kForbiddenPlaylists =
    L"Spotify refused the request (HTTP 403). If you connected before playlists were supported, reconnect in "
    L"Settings > Spotify to grant the playlist permission.";

// Fills `track` from a Spotify track object. False for anything that cannot be played as a track.
bool parseTrack(const net::JsonValue& item, Track& track) {
    if (item.kind != net::JsonValue::Object) return false;  // the API may return null entries
    const std::string type = item.getString("type");
    if (!type.empty() && type != "track") return false;      // podcast episodes
    if (const net::JsonValue* local = item.find("is_local"); local && local->text == "true") return false;
    // With a market, Spotify marks tracks that cannot be played there; skip them.
    if (const net::JsonValue* playable = item.find("is_playable"); playable && playable->text == "false") return false;
    track = Track{};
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
    track.trackNumber = int(item.getInt("track_number"));
    if (const net::JsonValue* album = item.find("album")) {
        track.album = fromUtf8(album->getString("name"));
        if (const net::JsonValue* images = album->find("images"); images && images->kind == net::JsonValue::Array &&
                                                                  !images->items.empty())
            track.imageUrl = fromUtf8(images->items[0].getString("url"));  // Spotify lists the largest first
    }
    return !track.uri.empty() && !track.title.empty();
}

bool parsePlaylist(const net::JsonValue& item, PlaylistInfo& info) {
    if (item.kind != net::JsonValue::Object) return false;
    info = PlaylistInfo{};
    info.id = fromUtf8(item.getString("id"));
    info.name = fromUtf8(item.getString("name"));
    if (const net::JsonValue* owner = item.find("owner"); owner && owner->kind == net::JsonValue::Object) {
        info.owner = fromUtf8(owner->getString("display_name"));
        if (info.owner.empty()) info.owner = fromUtf8(owner->getString("id"));
    }
    // The track count lives under "tracks" (older API) or "items" (newer API).
    const net::JsonValue* count = item.find("items");
    if (!count || count->kind != net::JsonValue::Object) count = item.find("tracks");
    if (count && count->kind == net::JsonValue::Object) info.trackCount = int(count->getInt("total", -1));
    return !info.id.empty() && !info.name.empty();
}

// "next" is null on the last page; when it is missing altogether a full page is the best hint.
bool computeHasMore(const net::JsonValue& page, size_t rawCount, int limit) {
    if (const net::JsonValue* next = page.find("next")) return !next->text.empty() && next->kind == net::JsonValue::String;
    return int(rawCount) >= limit;
}

bool readPlaylists(const net::JsonValue& page, int limit, std::vector<PlaylistInfo>& out, bool& hasMore, int& consumed,
                   std::wstring& error) {
    const net::JsonValue* items = page.find("items");
    if (!items || items->kind != net::JsonValue::Array) { error = L"Unexpected answer from Spotify."; return false; }
    consumed = int(items->items.size());
    for (const net::JsonValue& item : items->items) {
        PlaylistInfo info;
        if (parsePlaylist(item, info)) out.push_back(std::move(info));
    }
    hasMore = computeHasMore(page, items->items.size(), limit);
    return true;
}

}  // namespace

bool searchTracks(const std::wstring& accessToken, const std::wstring& query, int offset,
                  std::vector<Track>& out, bool& hasMore, std::wstring& error) {
    out.clear();
    hasMore = false;
    if (query.empty()) { error = L"Type something to search for."; return false; }

    const std::wstring url = L"https://api.spotify.com/v1/search?type=track&limit=" +
                             std::to_wstring(kSearchPageSize) + L"&offset=" + std::to_wstring(offset) +
                             L"&market=from_token&q=" +  // only tracks playable in the account's country
                             fromUtf8(urlEncode(toUtf8(query)));
    net::JsonValue root;
    int status = 0;
    if (!getJson(accessToken, url, kForbiddenGeneric, root, status, error)) return false;
    const net::JsonValue* tracks = root.find("tracks");
    const net::JsonValue* items = tracks ? tracks->find("items") : nullptr;
    if (!items || items->kind != net::JsonValue::Array) { error = L"Unexpected answer from Spotify."; return false; }

    for (const net::JsonValue& item : items->items) {
        Track track;
        if (parseTrack(item, track)) out.push_back(std::move(track));
    }
    // "total" may be absent in development mode; a full page is then the best hint that more exists.
    const long long total = tracks->getInt("total", -1);
    hasMore = total >= 0 ? (offset + int(items->items.size()) < total)
                         : int(items->items.size()) >= kSearchPageSize;
    return true;
}

bool trackById(const std::wstring& accessToken, const std::wstring& id, Track& out, std::wstring& error) {
    const std::wstring url = L"https://api.spotify.com/v1/tracks/" + fromUtf8(urlEncode(toUtf8(id))) +
                             L"?market=from_token";
    net::JsonValue root;
    int status = 0;
    if (!getJson(accessToken, url, kForbiddenGeneric, root, status, error)) return false;
    if (!parseTrack(root, out)) { error = L"This track is not available in your country."; return false; }
    return true;
}

bool searchPlaylists(const std::wstring& accessToken, const std::wstring& query, int offset,
                     std::vector<PlaylistInfo>& out, bool& hasMore, int& consumed, std::wstring& error) {
    out.clear();
    hasMore = false;
    consumed = 0;
    if (query.empty()) { error = L"Type something to search for."; return false; }
    const std::wstring url = L"https://api.spotify.com/v1/search?type=playlist&limit=" +
                             std::to_wstring(kSearchPageSize) + L"&offset=" + std::to_wstring(offset) + L"&q=" +
                             fromUtf8(urlEncode(toUtf8(query)));
    net::JsonValue root;
    int status = 0;
    if (!getJson(accessToken, url, kForbiddenGeneric, root, status, error)) return false;
    const net::JsonValue* playlists = root.find("playlists");
    if (!playlists) { error = L"Unexpected answer from Spotify."; return false; }
    return readPlaylists(*playlists, kSearchPageSize, out, hasMore, consumed, error);
}

bool myPlaylists(const std::wstring& accessToken, int offset, std::vector<PlaylistInfo>& out, bool& hasMore,
                 int& consumed, std::wstring& error) {
    out.clear();
    hasMore = false;
    consumed = 0;
    const std::wstring url = L"https://api.spotify.com/v1/me/playlists?limit=" + std::to_wstring(kListPageSize) +
                             L"&offset=" + std::to_wstring(offset);
    net::JsonValue root;
    int status = 0;
    if (!getJson(accessToken, url, kForbiddenPlaylists, root, status, error)) return false;
    return readPlaylists(root, kListPageSize, out, hasMore, consumed, error);
}

bool playlistTracks(const std::wstring& accessToken, const std::wstring& playlistId, int offset,
                    std::vector<Track>& out, bool& hasMore, int& consumed, std::wstring& error) {
    out.clear();
    hasMore = false;
    consumed = 0;
    const std::wstring base = L"https://api.spotify.com/v1/playlists/" + fromUtf8(urlEncode(toUtf8(playlistId)));
    const std::wstring query = L"?limit=" + std::to_wstring(kListPageSize) + L"&offset=" + std::to_wstring(offset) +
                               L"&market=from_token";
    // Spotify renamed /tracks to /items in 2026; try the new name first and fall back to the old one.
    net::JsonValue root;
    int status = 0;
    std::wstring err;
    bool ok = getJson(accessToken, base + L"/items" + query, kForbiddenPlaylists, root, status, err);
    if (!ok && status == 404) {
        err.clear();
        root = net::JsonValue();
        ok = getJson(accessToken, base + L"/tracks" + query, kForbiddenPlaylists, root, status, err);
    }
    if (!ok) { error = err; return false; }

    const net::JsonValue* items = root.find("items");
    if (!items || items->kind != net::JsonValue::Array) { error = L"Unexpected answer from Spotify."; return false; }
    consumed = int(items->items.size());
    for (const net::JsonValue& entry : items->items) {
        if (entry.kind != net::JsonValue::Object) continue;
        const net::JsonValue* inner = entry.find("item");  // newer name
        if (!inner || inner->kind != net::JsonValue::Object) inner = entry.find("track");
        if (!inner) continue;
        Track track;
        if (parseTrack(*inner, track)) out.push_back(std::move(track));
    }
    hasMore = computeHasMore(root, items->items.size(), kListPageSize);
    return true;
}

}  // namespace spotify
