#include "playlist/PlaylistIo.h"

#include <windows.h>
#ifdef _WIN32
#include <wincodec.h>
#include <wrl/client.h>
#endif

#include <algorithm>
#include <cstdlib>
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

bool isUrlLike(const std::wstring& text);  // defined with the XSPF helpers below

// Streams and Spotify tracks have no tags to read, so their names come from the playlist file;
// local files keep getting theirs from the tag reader.
PlaylistEntry makeEntry(const std::wstring& path, const std::wstring& title, double durationSec) {
    PlaylistEntry entry;
    entry.path = path;
    entry.durationSec = durationSec > 0 ? durationSec : -1;
    if (isUrlLike(path)) entry.title = title;
    return entry;
}

void parseM3u(const std::wstring& text, const std::filesystem::path& baseDir, std::vector<PlaylistEntry>& out) {
    double pendingDuration = -1;
    std::wstring pendingTitle;
    for (const auto& line : splitLines(text)) {
        if (line.empty()) continue;
        if (line[0] == L'#') {
            if (line.rfind(L"#EXTINF:", 0) == 0) {  // "#EXTINF:<seconds>,<title>"
                const std::wstring rest = line.substr(8);
                pendingDuration = std::wcstod(rest.c_str(), nullptr);
                const size_t comma = rest.find(L',');
                pendingTitle = comma == std::wstring::npos ? std::wstring() : trim(rest.substr(comma + 1));
            }
            continue;  // #EXTM3U and other comments
        }
        out.push_back(makeEntry(resolveEntry(line, baseDir), pendingTitle, pendingDuration));
        pendingDuration = -1;
        pendingTitle.clear();
    }
}

struct PlsItem {
    std::wstring file, title;
    double length = -1;
};

// "file12" with prefix "file" -> 12.
bool plsKey(const std::wstring& key, const std::wstring& prefix, int& number) {
    if (key.size() <= prefix.size() || key.compare(0, prefix.size(), prefix) != 0) return false;
    number = 0;
    for (size_t i = prefix.size(); i < key.size(); ++i) {
        if (key[i] < L'0' || key[i] > L'9') return false;
        number = number * 10 + (key[i] - L'0');
        if (number > 1000000) return false;
    }
    return true;
}

void parsePls(const std::wstring& text, const std::filesystem::path& baseDir, std::vector<PlaylistEntry>& out) {
    std::map<int, PlsItem> items;  // ordered by entry number
    for (const auto& line : splitLines(text)) {
        const size_t eqPos = line.find(L'=');
        if (eqPos == std::wstring::npos) continue;
        const std::wstring key = lowerW(trim(line.substr(0, eqPos)));
        const std::wstring value = trim(line.substr(eqPos + 1));
        int number = 0;
        if (plsKey(key, L"file", number)) {
            if (!value.empty()) items[number].file = resolveEntry(value, baseDir);
        } else if (plsKey(key, L"title", number)) {
            items[number].title = value;
        } else if (plsKey(key, L"length", number)) {
            items[number].length = std::wcstod(value.c_str(), nullptr);
        }
    }
    for (auto& item : items)
        if (!item.second.file.empty()) out.push_back(makeEntry(item.second.file, item.second.title, item.second.length));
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


bool isXspf(const std::wstring& path) {
    return lowerW(std::filesystem::path(path).extension().wstring()) == L".xspf";
}

// ---- XSPF (https://www.xspf.org/spec) ----

std::string xmlEscape(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char ch : text) {
        switch (ch) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default:
                if (ch < 0x20 && ch != '\t' && ch != '\n' && ch != '\r') break;  // illegal in XML 1.0
                out += static_cast<char>(ch);
        }
    }
    return out;
}

// Same escaping as Qt's QUrl::toPercentEncoding(text, "/ "), which Strawberry uses for XSPF:
// everything except letters, digits, - . _ ~ and the kept characters "/" and " " is escaped.
std::string percentEncode(const std::string& utf8) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char ch : utf8) {
        const bool safe = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                          ch == '-' || ch == '.' || ch == '_' || ch == '~' || ch == '/' || ch == ' ';
        if (safe) {
            out += static_cast<char>(ch);
        } else {
            out += '%';
            out += hex[ch >> 4];
            out += hex[ch & 15];
        }
    }
    return out;
}

bool isUrlLike(const std::wstring& text) {
    return text.find(L"://") != std::wstring::npos || text.rfind(L"spotify:", 0) == 0;
}

// <location> / <image> text as Strawberry writes it: absolute path with "/" separators (or the URL as
// is), percent-encoded. That is why "C:\\Music\\a.mp3" ends up as "C%3A/Music/a.mp3".
std::string entryToLocation(const std::wstring& path) {
    std::wstring normalized = path;
    if (!isUrlLike(path)) std::replace(normalized.begin(), normalized.end(), L'\\', L'/');
    return percentEncode(wideToUtf8(normalized));
}

// Pixel count of an image, 0 if it can't be decoded (such files are skipped, as Strawberry does).
long long imagePixels(const std::filesystem::path& file) {
#ifdef _WIN32
    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
        return 0;
    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnDemand, &decoder)))
        return 0;
    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    UINT w = 0, h = 0;
    if (FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&w, &h))) return 0;
    return static_cast<long long>(w) * h;
#else
    std::error_code ec;
    return static_cast<long long>(std::filesystem::file_size(file, ec));  // test builds only
#endif
}

// Strawberry's cover pick (CollectionWatcher::ArtForSong): the images in the track's own folder; a single
// one is used as is, otherwise the biggest of those whose name contains "front", else "cover", else all.
std::wstring findCoverImage(const std::filesystem::path& audioFile, std::map<std::wstring, std::wstring>& cache) {
    const std::filesystem::path dir = audioFile.parent_path();
    const std::wstring key = dir.wstring();
    if (auto it = cache.find(key); it != cache.end()) return it->second;

    static const wchar_t* exts[] = {L".jpg", L".jpeg", L".jp2", L".png", L".gif", L".tiff", L".tif", L".webp"};
    std::vector<std::filesystem::path> images;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fileEc;
        if (!it->is_regular_file(fileEc)) continue;
        const std::wstring ext = lowerW(it->path().extension().wstring());
        if (std::any_of(std::begin(exts), std::end(exts), [&](const wchar_t* e) { return ext == e; }))
            images.push_back(it->path());
    }
    std::sort(images.begin(), images.end());

    std::wstring result;
    if (images.size() == 1) {
        result = images[0].generic_wstring();
    } else if (images.size() > 1) {
        std::vector<std::filesystem::path> filtered;
        for (const wchar_t* pattern : {L"front", L"cover"}) {
            for (const auto& image : images)
                if (lowerW(image.filename().wstring()).find(pattern) != std::wstring::npos) filtered.push_back(image);
            if (!filtered.empty()) break;
        }
        if (filtered.empty()) filtered = images;
        long long biggest = 0;
        for (const auto& image : filtered) {
            const long long pixels = imagePixels(image);
            if (pixels > biggest) { biggest = pixels; result = image.generic_wstring(); }
        }
    }
    cache[key] = result;
    return result;
}

std::string percentDecode(const std::string& text) {
    std::string out;
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() && hexVal(text[i + 1]) >= 0 && hexVal(text[i + 2]) >= 0) {
            out += static_cast<char>(hexVal(text[i + 1]) * 16 + hexVal(text[i + 2]));
            i += 2;
        } else {
            out += text[i];
        }
    }
    return out;
}

void appendUtf8(std::string& out, unsigned long cp) {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

std::string xmlUnescape(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '&') { out += text[i]; continue; }
        const size_t semi = text.find(';', i);
        if (semi == std::string::npos || semi - i > 10) { out += text[i]; continue; }
        const std::string name = text.substr(i + 1, semi - i - 1);
        if (name == "amp") out += '&';
        else if (name == "lt") out += '<';
        else if (name == "gt") out += '>';
        else if (name == "quot") out += '"';
        else if (name == "apos") out += '\'';
        else if (name.size() > 1 && name[0] == '#') {
            const bool isHex = name[1] == 'x' || name[1] == 'X';
            const unsigned long cp = std::strtoul(name.c_str() + (isHex ? 2 : 1), nullptr, isHex ? 16 : 10);
            if (cp == 0 || cp > 0x10FFFF) { out += text[i]; continue; }
            appendUtf8(out, cp);
        } else { out += text[i]; continue; }
        i = semi;
    }
    return out;
}

// Text of the first <name>...</name> inside xml[from, to), XML-unescaped and trimmed; empty if missing.
std::string xmlChild(const std::string& xml, size_t from, size_t to, const char* name) {
    const std::string open = std::string("<") + name + ">";
    const size_t openPos = xml.find(open, from);
    if (openPos == std::string::npos || openPos >= to) return {};
    const size_t valueStart = openPos + open.size();
    const size_t closePos = xml.find(std::string("</") + name + ">", valueStart);
    if (closePos == std::string::npos || closePos > to) return {};
    std::string value = xmlUnescape(xml.substr(valueStart, closePos - valueStart));
    const size_t first = value.find_first_not_of(" \t\r\n"), last = value.find_last_not_of(" \t\r\n");
    return first == std::string::npos ? std::string() : value.substr(first, last - first + 1);
}

// A <location>/<image> value: file:/// URIs, other URLs, and the scheme-less percent-encoded text that
// Strawberry writes ("C%3A/Music/a.mp3", "spotify%3Atrack%3A<id>", "https%3A//host/x.jpg").
std::wstring xspfValueToWide(const std::string& loc) {
    if (loc.rfind("file://", 0) == 0) {
        std::string rest = loc.substr(7);  // "/C:/x" (empty host) or "server/share/x" (UNC)
        if (!rest.empty() && rest[0] != '/') rest = "//" + rest;
        else if (rest.size() >= 3 && rest[0] == '/' && rest[2] == ':') rest.erase(0, 1);
        return utf8ToWide(percentDecode(rest));
    }
    if (loc.find("://") != std::string::npos || loc.rfind("spotify:", 0) == 0)
        return utf8ToWide(loc);  // plain URL: leave the encoding alone
    return utf8ToWide(percentDecode(loc));
}

// Every <track>: location plus title, creator, album, duration (ms), trackNum and image.
void parseXspf(const std::string& xml, const std::filesystem::path& baseDir, std::vector<PlaylistEntry>& out) {
    size_t pos = 0;
    while ((pos = xml.find("<track", pos)) != std::string::npos) {
        const size_t after = pos + 6;
        if (after >= xml.size() || (xml[after] != '>' && xml[after] != ' ' && xml[after] != '\n' &&
                                    xml[after] != '\r' && xml[after] != '\t')) {
            pos = after;  // <trackList>, not <track>
            continue;
        }
        size_t end = xml.find("</track>", after);
        if (end == std::string::npos) end = xml.size();
        const std::string loc = xmlChild(xml, after, end, "location");
        const std::wstring wide = loc.empty() ? std::wstring() : xspfValueToWide(loc);
        if (!wide.empty()) {
            PlaylistEntry entry;
            entry.path = resolveEntry(wide, baseDir);
            entry.tagTitle = utf8ToWide(xmlChild(xml, after, end, "title"));
            entry.artist = utf8ToWide(xmlChild(xml, after, end, "creator"));
            entry.album = utf8ToWide(xmlChild(xml, after, end, "album"));
            const std::string durationMs = xmlChild(xml, after, end, "duration");
            if (!durationMs.empty()) {
                const double ms = std::strtod(durationMs.c_str(), nullptr);
                if (ms > 0) entry.durationSec = ms / 1000.0;
            }
            const std::string trackNum = xmlChild(xml, after, end, "trackNum");
            if (!trackNum.empty()) entry.trackNum = std::max(0, std::atoi(trackNum.c_str()));
            if (isUrlLike(entry.path)) {
                if (!entry.tagTitle.empty())
                    entry.title = entry.artist.empty() ? entry.tagTitle : entry.artist + L" - " + entry.tagTitle;
                const std::string image = xmlChild(xml, after, end, "image");
                if (!image.empty()) entry.imageUrl = xspfValueToWide(image);
            }
            out.push_back(std::move(entry));
        }
        pos = end;
    }
}

}  // namespace

bool isPlaylistFile(const std::wstring& path) {
    const std::wstring ext = lowerW(std::filesystem::path(path).extension().wstring());
    return ext == L".m3u" || ext == L".m3u8" || ext == L".pls" || ext == L".xspf";
}

bool loadPlaylistEntries(const std::wstring& path, std::vector<PlaylistEntry>& out) {
    std::string bytes;
    if (!readFile(path, bytes)) return false;
    const std::wstring text = utf8ToWide(bytes);
    const std::filesystem::path baseDir = std::filesystem::path(path).parent_path();
    if (isPls(path)) parsePls(text, baseDir, out);
    else if (isXspf(path)) parseXspf(wideToUtf8(text), baseDir, out);
    else parseM3u(text, baseDir, out);
    return true;
}

bool loadPlaylistFile(const std::wstring& path, std::vector<std::wstring>& outPaths) {
    std::vector<PlaylistEntry> entries;
    if (!loadPlaylistEntries(path, entries)) return false;
    for (const PlaylistEntry& entry : entries) outPaths.push_back(entry.path);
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
    } else if (isXspf(path)) {
        // Same fields and rules as Strawberry's XSPF writer: location, title, creator, album, duration (ms),
        // trackNum and image; the optional ones are left out when unknown.
        const std::string name = wideToUtf8(std::filesystem::path(path).stem().wstring());
        out += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n";
        out += "<playlist version=\"1\" xmlns=\"http://xspf.org/ns/0/\">\r\n";
        out += "  <title>" + xmlEscape(name) + "</title>\r\n";
        out += "  <trackList>\r\n";
        std::map<std::wstring, std::wstring> coverCache;  // folder -> cover, so a big album is scanned once
        for (size_t i = 0; i < count; ++i) {
            const PlaylistEntry& entry = playlist.at(i);
            out += "    <track>\r\n";
            out += "      <location>" + xmlEscape(entryToLocation(entry.path)) + "</location>\r\n";
            const std::wstring& trackTitle = entry.tagTitle.empty() ? entry.title : entry.tagTitle;
            out += "      <title>" + xmlEscape(wideToUtf8(trackTitle)) + "</title>\r\n";
            if (!entry.artist.empty()) out += "      <creator>" + xmlEscape(wideToUtf8(entry.artist)) + "</creator>\r\n";
            if (!entry.album.empty()) out += "      <album>" + xmlEscape(wideToUtf8(entry.album)) + "</album>\r\n";
            if (entry.durationSec >= 0)  // milliseconds, rounded down like Strawberry
                out += "      <duration>" + std::to_string(static_cast<long long>(entry.durationSec * 1000.0)) +
                       "</duration>\r\n";
            if (entry.trackNum > 0) out += "      <trackNum>" + std::to_string(entry.trackNum) + "</trackNum>\r\n";
            std::wstring image = entry.imageUrl;
            if (image.empty() && !isUrlLike(entry.path)) image = findCoverImage(std::filesystem::path(entry.path), coverCache);
            if (!image.empty()) out += "      <image>" + xmlEscape(entryToLocation(image)) + "</image>\r\n";
            out += "    </track>\r\n";
        }
        out += "  </trackList>\r\n</playlist>\r\n";
    } else {
        out += "#EXTM3U\r\n";
        for (size_t i = 0; i < count; ++i) {
            const PlaylistEntry& entry = playlist.at(i);
            // Always written, with -1 for an unknown length, so streams and Spotify tracks keep their names.
            out += "#EXTINF:" +
                   std::to_string(entry.durationSec >= 0 ? static_cast<long long>(entry.durationSec + 0.5) : -1LL) + "," +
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
