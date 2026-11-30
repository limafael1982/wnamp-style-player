#include "playlist/PlaylistIo.h"

#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>

namespace {

std::wstring lowerW(std::wstring text) {
    for (auto& ch : text) ch = static_cast<wchar_t>(std::towlower(ch));
    return text;
}

std::wstring utf8ToWide(const std::string& narrow, bool* valid = nullptr) {
    if (valid) *valid = true;
    if (narrow.empty()) return {};
    int wideLen =
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, narrow.data(), static_cast<int>(narrow.size()), nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (wideLen == 0) {  // not valid UTF-8: old .m3u files use the ANSI code page
        if (valid) *valid = false;
        codePage = CP_ACP;
        flags = 0;
        wideLen = MultiByteToWideChar(codePage, flags, narrow.data(), static_cast<int>(narrow.size()), nullptr, 0);
        if (wideLen == 0) return {};
    }
    std::wstring wide(static_cast<size_t>(wideLen), L'\0');
    MultiByteToWideChar(codePage, flags, narrow.data(), static_cast<int>(narrow.size()), wide.data(), wideLen);
    return wide;
}

std::string wideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int byteLen =
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string narrow(static_cast<size_t>(byteLen), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), narrow.data(), byteLen, nullptr,
                         nullptr);
    return narrow;
}

std::wstring trim(const std::wstring& text) {
    const size_t first = text.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) return {};
    const size_t last = text.find_last_not_of(L" \t\r\n");
    return text.substr(first, last - first + 1);
}

std::vector<std::wstring> splitLines(const std::wstring& text) {
    std::vector<std::wstring> lines;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring::npos) end = text.size();
        lines.push_back(trim(text.substr(start, end - start)));
        start = end + 1;
    }
    return lines;
}

bool readFile(const std::wstring& path, std::string& out) {
    std::ifstream file(std::filesystem::path(path), std::ios::binary);
    if (!file) return false;
    out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF &&
        static_cast<unsigned char>(out[1]) == 0xBB && static_cast<unsigned char>(out[2]) == 0xBF)
        out.erase(0, 3);  // UTF-8 BOM
    return true;
}

// Resolves an entry against the playlist's folder unless it is absolute or a URL.
std::wstring resolveEntry(const std::wstring& entry, const std::filesystem::path& baseDir) {
    if (entry.find(L"://") != std::wstring::npos) return entry;  // stream URL
    if (entry.rfind(L"spotify:", 0) == 0) return entry;           // spotify:track:<id> is a URI, not a path
    std::wstring normalized = entry;
    std::replace(normalized.begin(), normalized.end(), L'/', L'\\');
    std::filesystem::path entryPath(normalized);
    if (entryPath.is_absolute()) return entryPath.wstring();
    if (entryPath.has_root_name() || entryPath.has_root_directory()) return entryPath.wstring();  // e.g. "\music\a.mp3"
    return (baseDir / entryPath).lexically_normal().wstring();
}

void parseM3u(const std::wstring& text, const std::filesystem::path& baseDir, std::vector<std::wstring>& out) {
    for (const auto& line : splitLines(text)) {
        if (line.empty() || line[0] == L'#') continue;  // #EXTM3U / #EXTINF / comments
        out.push_back(resolveEntry(line, baseDir));
    }
}

void parsePls(const std::wstring& text, const std::filesystem::path& baseDir, std::vector<std::wstring>& out) {
    std::map<int, std::wstring> filesByIndex;  // ordered by entry number
    for (const auto& line : splitLines(text)) {
        const size_t eqPos = line.find(L'=');
        if (eqPos == std::wstring::npos) continue;
        const std::wstring key = lowerW(trim(line.substr(0, eqPos)));
        if (key.size() <= 4 || key.compare(0, 4, L"file") != 0) continue;
        int entryNumber = 0;
        bool validNumber = true;
        for (size_t i = 4; i < key.size(); ++i) {
            if (key[i] < L'0' || key[i] > L'9') { validNumber = false; break; }
            entryNumber = entryNumber * 10 + (key[i] - L'0');
            if (entryNumber > 1000000) { validNumber = false; break; }
        }
        if (!validNumber) continue;
        const std::wstring value = trim(line.substr(eqPos + 1));
        if (!value.empty()) filesByIndex[entryNumber] = resolveEntry(value, baseDir);
    }
    for (auto& entry : filesByIndex) out.push_back(std::move(entry.second));
}


// ---- XSPF ---------------------------------------------------------------------------------

std::wstring decodeXmlEntities(const std::wstring& in) {
    std::wstring out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] != L'&') { out.push_back(in[i]); continue; }
        const size_t semi = in.find(L';', i);
        if (semi == std::wstring::npos || semi - i > 10) { out.push_back(in[i]); continue; }
        const std::wstring ent = in.substr(i + 1, semi - i - 1);
        if (ent == L"amp") out.push_back(L'&');
        else if (ent == L"lt") out.push_back(L'<');
        else if (ent == L"gt") out.push_back(L'>');
        else if (ent == L"quot") out.push_back(L'"');
        else if (ent == L"apos") out.push_back(L'\'');
        else if (ent.size() > 1 && ent[0] == L'#') {
            const bool hex = ent[1] == L'x' || ent[1] == L'X';
            unsigned long cp = 0;
            try { cp = std::stoul(ent.substr(hex ? 2 : 1), nullptr, hex ? 16 : 10); } catch (...) { cp = 0; }
            if (cp == 0 || cp > 0x10FFFF) { out.push_back(in[i]); continue; }
            if (cp >= 0x10000) {  // surrogate pair
                cp -= 0x10000;
                out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
                out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
            } else {
                out.push_back(static_cast<wchar_t>(cp));
            }
        } else { out.push_back(in[i]); continue; }
        i = semi;
    }
    return out;
}

// %XX escapes are UTF-8 bytes; decode them back to wide characters.
std::wstring percentDecode(const std::wstring& in) {
    if (in.find(L'%') == std::wstring::npos) return in;
    std::string bytes;
    auto hexVal = [](wchar_t c) -> int {
        if (c >= L'0' && c <= L'9') return c - L'0';
        if (c >= L'a' && c <= L'f') return c - L'a' + 10;
        if (c >= L'A' && c <= L'F') return c - L'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == L'%' && i + 2 < in.size() && hexVal(in[i + 1]) >= 0 && hexVal(in[i + 2]) >= 0) {
            bytes.push_back(static_cast<char>(hexVal(in[i + 1]) * 16 + hexVal(in[i + 2])));
            i += 2;
        } else if (in[i] >= 0xD800 && in[i] <= 0xDBFF && i + 1 < in.size()) {  // keep surrogate pairs together
            bytes += wideToUtf8(in.substr(i, 2));
            ++i;
        } else {
            bytes += wideToUtf8(std::wstring(1, in[i]));
        }
    }
    return utf8ToWide(bytes);
}

// Turns an XSPF <location> into a path or stream URL.
std::wstring xspfLocationToEntry(std::wstring loc, const std::filesystem::path& baseDir) {
    loc = trim(decodeXmlEntities(loc));
    if (loc.empty()) return {};
    if (lowerW(loc.substr(0, 7)) == L"file://") {
        loc.erase(0, 7);
        if (loc.rfind(L"localhost/", 0) == 0) loc.erase(0, 9);
        // file:///C:/x -> "/C:/x" -> "C:/x"; file:///srv/x stays rooted
        if (loc.size() >= 3 && loc[0] == L'/' && loc[2] == L':') loc.erase(0, 1);
    } else if (loc.find(L"://") != std::wstring::npos || loc.rfind(L"spotify:", 0) == 0) {
        return loc;  // http(s) stream or spotify URI: keep untouched
    }
    // Plain (non-scheme) locations are also percent-encoded in practice, e.g. "C%3A/Music/a%20b.flac"
    // or "spotify%3Atrack%3A<id>".
    return resolveEntry(percentDecode(loc), baseDir);
}

// Text of the first <tag>...</tag> inside [from, to), entity-decoded; empty if absent.
std::wstring xmlChildText(const std::wstring& text, const std::wstring& lower, const std::wstring& tag, size_t from,
                          size_t to) {
    const std::wstring open = L"<" + tag + L">";
    const size_t a = lower.find(open, from);
    if (a == std::wstring::npos || a >= to) return {};
    const size_t valueStart = a + open.size();
    const size_t b = lower.find(L"</" + tag + L">", valueStart);
    if (b == std::wstring::npos || b > to) return {};
    return trim(decodeXmlEntities(text.substr(valueStart, b - valueStart)));
}

void parseXspf(const std::wstring& text, const std::filesystem::path& baseDir, std::vector<PlaylistEntry>& out) {
    const std::wstring lower = lowerW(text);
    size_t pos = 0;
    while (true) {
        const size_t trackStart = lower.find(L"<track", pos);
        if (trackStart == std::wstring::npos) break;
        const size_t after = trackStart + 6;
        if (after < lower.size() && lower[after] != L'>' && lower[after] != L' ' && lower[after] != L'\t' &&
            lower[after] != L'\r' && lower[after] != L'\n' && lower[after] != L'/') {  // e.g. <trackList>
            pos = after;
            continue;
        }
        size_t trackEnd = lower.find(L"</track>", after);
        if (trackEnd == std::wstring::npos) trackEnd = lower.size();

        PlaylistEntry entry;
        entry.path = xspfLocationToEntry(xmlChildText(text, lower, L"location", after, trackEnd), baseDir);
        if (!entry.path.empty()) {
            const std::wstring title = xmlChildText(text, lower, L"title", after, trackEnd);
            const std::wstring creator = xmlChildText(text, lower, L"creator", after, trackEnd);
            // Same "Artist - Title" form the Spotify search window uses.
            if (!title.empty()) entry.title = creator.empty() ? title : creator + L" - " + title;
            const std::wstring duration = xmlChildText(text, lower, L"duration", after, trackEnd);  // milliseconds
            if (!duration.empty()) {
                try {
                    const double ms = std::stod(duration);
                    if (ms > 0) entry.durationSec = ms / 1000.0;
                } catch (...) {}
            }
            out.push_back(std::move(entry));
        }
        pos = trackEnd;
    }
}

bool isXspf(const std::wstring& path) {
    return lowerW(std::filesystem::path(path).extension().wstring()) == L".xspf";
}

bool isPls(const std::wstring& path) {
    return lowerW(std::filesystem::path(path).extension().wstring()) == L".pls";
}

}  // namespace

bool loadPlaylistEntries(const std::wstring& path, std::vector<PlaylistEntry>& outEntries) {
    std::string bytes;
    if (!readFile(path, bytes)) return false;
    const std::wstring text = utf8ToWide(bytes);
    const std::filesystem::path baseDir = std::filesystem::path(path).parent_path();
    if (isXspf(path)) {
        parseXspf(text, baseDir, outEntries);
        return true;
    }
    std::vector<std::wstring> paths;
    if (isPls(path)) parsePls(text, baseDir, paths);
    else parseM3u(text, baseDir, paths);
    for (auto& p : paths) {
        PlaylistEntry entry;
        entry.path = std::move(p);
        outEntries.push_back(std::move(entry));
    }
    return true;
}

bool loadPlaylistFile(const std::wstring& path, std::vector<std::wstring>& outPaths) {
    std::vector<PlaylistEntry> entries;
    if (!loadPlaylistEntries(path, entries)) return false;
    for (auto& entry : entries) outPaths.push_back(std::move(entry.path));
    return true;
}

bool savePlaylistFile(const std::wstring& path, const Playlist& playlist) {
    std::string out;
    const size_t count = playlist.size();
    if (isPls(path)) {
        out += "[playlist]\r\n";
        for (size_t i = 0; i < count; ++i) {
            const PlaylistEntry& entry = playlist.at(i);
            const std::string entryIndex = std::to_string(i + 1);
            out += "File" + entryIndex + "=" + wideToUtf8(entry.path) + "\r\n";
            out += "Title" + entryIndex + "=" + wideToUtf8(entry.title) + "\r\n";
            out += "Length" + entryIndex + "=" +
                   std::to_string(entry.durationSec >= 0 ? static_cast<long long>(entry.durationSec + 0.5) : -1LL) +
                   "\r\n";
        }
        out += "NumberOfEntries=" + std::to_string(count) + "\r\nVersion=2\r\n";
    } else {
        out += "#EXTM3U\r\n";
        for (size_t i = 0; i < count; ++i) {
            const PlaylistEntry& entry = playlist.at(i);
            if (entry.durationSec >= 0)
                out += "#EXTINF:" + std::to_string(static_cast<long long>(entry.durationSec + 0.5)) + "," +
                       wideToUtf8(entry.title) + "\r\n";
            out += wideToUtf8(entry.path) + "\r\n";
        }
    }
    std::ofstream file(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file.write(out.data(), static_cast<std::streamsize>(out.size()));
    return static_cast<bool>(file);
}

bool isPlaylistFile(const std::wstring& path) {
    const std::wstring ext = lowerW(std::filesystem::path(path).extension().wstring());
    return ext == L".m3u" || ext == L".m3u8" || ext == L".pls" || ext == L".xspf";
}

const wchar_t* playlistFilePatterns() { return L"*.m3u;*.m3u8;*.pls;*.xspf"; }

size_t addPathsExpandingPlaylists(Playlist& pl, const std::vector<std::wstring>& paths) {
    const size_t before = pl.size();
    for (const auto& path : paths) {
        if (!isPlaylistFile(path)) {
            pl.add(path);
            continue;
        }
        std::vector<PlaylistEntry> entries;
        if (!loadPlaylistEntries(path, entries)) continue;
        for (const auto& entry : entries) {
            pl.add(entry.path, entry.title);
            if (entry.durationSec > 0) pl.setDuration(pl.size() - 1, entry.durationSec);
        }
    }
    return pl.size() - before;
}
