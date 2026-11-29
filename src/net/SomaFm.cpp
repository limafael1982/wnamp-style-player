#include "net/SomaFm.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <map>
#include <memory>

#include "net/Http.h"
#include "net/Json.h"

namespace net {
namespace {

std::wstring widen(const std::string& narrow) {
    if (narrow.empty()) return {};
    const int wideLen = MultiByteToWideChar(CP_UTF8, 0, narrow.data(), int(narrow.size()), nullptr, 0);
    std::wstring wide(size_t(wideLen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, narrow.data(), int(narrow.size()), wide.data(), wideLen);
    return wide;
}

}  // namespace

bool fetchSomaChannels(std::vector<RadioChannel>& out) {
    out.clear();
    std::string body;
    if (!httpGet(L"https://somafm.com/channels.json", body)) return false;
    JsonValue root;
    JsonParser parser(body);
    if (!parser.parseValue(root)) return false;
    const JsonValue* channelsNode = root.find("channels");
    if (!channelsNode || channelsNode->kind != JsonValue::Array) return false;
    for (const JsonValue& channelNode : channelsNode->items) {
        RadioChannel channel;
        channel.id = widen(channelNode.getString("id"));
        channel.title = widen(channelNode.getString("title"));
        channel.description = widen(channelNode.getString("description"));
        channel.genre = widen(channelNode.getString("genre"));
        const JsonValue* playlistsNode = channelNode.find("playlists");
        std::wstring bestUrl, anyUrl;
        int bestRank = -1;
        if (playlistsNode && playlistsNode->kind == JsonValue::Array) {
            for (const JsonValue& playlistNode : playlistsNode->items) {
                const std::string url = playlistNode.getString("url");
                const std::string format = playlistNode.getString("format");
                const std::string quality = playlistNode.getString("quality");
                if (url.empty()) continue;
                if (anyUrl.empty()) anyUrl = widen(url);
                int rank = 0;
                if (format == "mp3") rank += 2;
                else if (format == "aac" || format == "aacp") rank += 1;
                if (quality == "highest") rank += 2;
                else if (quality == "high") rank += 1;
                if (rank > bestRank) { bestRank = rank; bestUrl = widen(url); }
            }
        }
        channel.playlistUrl = bestUrl.empty() ? anyUrl : bestUrl;
        if (!channel.title.empty() && !channel.playlistUrl.empty()) out.push_back(std::move(channel));
    }
    std::sort(out.begin(), out.end(), [](const RadioChannel& lhs, const RadioChannel& rhs) {
        return _wcsicmp(lhs.title.c_str(), rhs.title.c_str()) < 0;
    });
    return !out.empty();
}

bool resolveStreamUrl(const std::wstring& playlistUrl, std::wstring& streamUrl) {
    streamUrl.clear();
    const bool isPlaylist =
        playlistUrl.find(L".pls") != std::wstring::npos || playlistUrl.find(L".m3u") != std::wstring::npos;
    if (!isPlaylist) { streamUrl = playlistUrl; return true; }
    std::string body;
    if (!httpGet(playlistUrl, body)) return false;
    size_t pos = 0;
    while (pos < body.size()) {
        size_t lineEnd = body.find('\n', pos);
        if (lineEnd == std::string::npos) lineEnd = body.size();
        std::string line = body.substr(pos, lineEnd - pos);
        pos = lineEnd + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind("File", 0) == 0) {
            const size_t eqPos = line.find('=');
            if (eqPos != std::string::npos) { streamUrl = widen(line.substr(eqPos + 1)); break; }
        } else if (line.rfind("http", 0) == 0) {
            streamUrl = widen(line);
            break;
        }
    }
    return !streamUrl.empty();
}

}  // namespace net
