#include "gdrive/GoogleDrive.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <wincrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <thread>

namespace gdrive {
namespace {

namespace fs = std::filesystem;

constexpr wchar_t kScope[] = L"https://www.googleapis.com/auth/drive.readonly";
constexpr wchar_t kAuthUrl[] = L"https://accounts.google.com/o/oauth2/v2/auth";
constexpr wchar_t kTokenUrl[] = L"https://oauth2.googleapis.com/token";
constexpr wchar_t kRevokeUrl[] = L"https://oauth2.googleapis.com/revoke";
constexpr wchar_t kApiBase[] = L"https://www.googleapis.com";
constexpr wchar_t kFolderMime[] = L"application/vnd.google-apps.folder";
constexpr wchar_t kLockName[] = L".lock";
constexpr int kAuthTimeoutSec = 180;

// ---- text ---------------------------------------------------------------------------------------

std::string toUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring toWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

std::wstring lower(std::wstring text) {
    for (auto& c : text) c = static_cast<wchar_t>(towlower(c));
    return text;
}

// Percent-encodes everything but the RFC 3986 unreserved characters, byte by byte in UTF-8.
std::string urlEncode(const std::string& text) {
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}
std::wstring urlEncodeW(const std::wstring& text) { return toWide(urlEncode(toUtf8(text))); }

std::string urlDecode(const std::string& text) {
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '+') {
            out += ' ';
        } else if (text[i] == '%' && i + 2 < text.size() && hexVal(text[i + 1]) >= 0 && hexVal(text[i + 2]) >= 0) {
            out += static_cast<char>(hexVal(text[i + 1]) * 16 + hexVal(text[i + 2]));
            i += 2;
        } else {
            out += text[i];
        }
    }
    return out;
}

std::string base64Url(const unsigned char* data, size_t size) {
    static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    for (size_t i = 0; i < size; i += 3) {
        const unsigned v = (unsigned(data[i]) << 16) | (i + 1 < size ? unsigned(data[i + 1]) << 8 : 0u) |
                           (i + 2 < size ? unsigned(data[i + 2]) : 0u);
        out += table[(v >> 18) & 63];
        out += table[(v >> 12) & 63];
        if (i + 1 < size) out += table[(v >> 6) & 63];
        if (i + 2 < size) out += table[v & 63];
    }
    return out;  // no padding, as PKCE wants
}

std::string randomToken(size_t bytes) {
    std::vector<unsigned char> buf(bytes);
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, buf.data(), static_cast<ULONG>(buf.size()),
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        return {};
    return base64Url(buf.data(), buf.size());
}

std::string sha256Base64Url(const std::string& text) {
    unsigned char digest[32] = {};
    if (!BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                                   reinterpret_cast<PUCHAR>(const_cast<char*>(text.data())),
                                   static_cast<ULONG>(text.size()), digest, sizeof(digest))))
        return {};
    return base64Url(digest, sizeof(digest));
}

// ---- JSON (just enough for Google's responses) ---------------------------------------------------

struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object } type = Type::Null;
    bool boolean = false;
    double number = 0;
    std::string text;
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> members;

    const Json* get(const char* key) const {
        for (const auto& m : members)
            if (m.first == key) return &m.second;
        return nullptr;
    }
    std::string str(const char* key) const {
        const Json* v = get(key);
        if (!v) return {};
        if (v->type == Type::String) return v->text;
        if (v->type == Type::Number) {
            char buf[32];
            snprintf(buf, sizeof(buf), "%.0f", v->number);
            return buf;
        }
        return {};
    }
    double num(const char* key, double fallback) const {
        const Json* v = get(key);
        if (!v) return fallback;
        if (v->type == Type::Number) return v->number;
        if (v->type == Type::String && !v->text.empty()) {
            char* end = nullptr;
            const double d = std::strtod(v->text.c_str(), &end);
            if (end && *end == '\0') return d;
        }
        return fallback;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& s) : s_(s) {}
    bool parse(Json& out) {
        if (!value(out, 0)) return false;
        skipWs();
        return pos_ == s_.size();
    }

private:
    void skipWs() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r')) ++pos_;
    }
    bool literal(const char* word) {
        const size_t n = strlen(word);
        if (s_.compare(pos_, n, word) != 0) return false;
        pos_ += n;
        return true;
    }
    static void appendUtf8(std::string& out, unsigned cp) {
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
    bool hex4(unsigned& out) {
        if (pos_ + 4 > s_.size()) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= unsigned(c - '0');
            else if (c >= 'a' && c <= 'f') out |= unsigned(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= unsigned(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool string(std::string& out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (pos_ >= s_.size()) return false;
            const char e = s_[pos_++];
            switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    unsigned cp = 0;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 6 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                        pos_ += 2;
                        unsigned low = 0;
                        if (!hex4(low)) return false;
                        if (low >= 0xDC00 && low <= 0xDFFF) cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }
    bool value(Json& out, int depth) {
        if (depth > 64) return false;
        skipWs();
        if (pos_ >= s_.size()) return false;
        const char c = s_[pos_];
        if (c == '{') {
            out.type = Json::Type::Object;
            ++pos_;
            skipWs();
            if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
            while (true) {
                skipWs();
                std::string key;
                if (!string(key)) return false;
                skipWs();
                if (pos_ >= s_.size() || s_[pos_] != ':') return false;
                ++pos_;
                Json v;
                if (!value(v, depth + 1)) return false;
                out.members.emplace_back(std::move(key), std::move(v));
                skipWs();
                if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
                if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
                return false;
            }
        }
        if (c == '[') {
            out.type = Json::Type::Array;
            ++pos_;
            skipWs();
            if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
            while (true) {
                Json v;
                if (!value(v, depth + 1)) return false;
                out.items.push_back(std::move(v));
                skipWs();
                if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
                if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
                return false;
            }
        }
        if (c == '"') { out.type = Json::Type::String; return string(out.text); }
        if (literal("true")) { out.type = Json::Type::Bool; out.boolean = true; return true; }
        if (literal("false")) { out.type = Json::Type::Bool; return true; }
        if (literal("null")) { out.type = Json::Type::Null; return true; }
        const char* start = s_.c_str() + pos_;
        char* end = nullptr;
        out.number = std::strtod(start, &end);
        if (end == start) return false;
        out.type = Json::Type::Number;
        pos_ += static_cast<size_t>(end - start);
        return true;
    }

    const std::string& s_;
    size_t pos_ = 0;
};

bool parseJson(const std::string& text, Json& out) { return JsonParser(text).parse(out); }

// Google's error text: {"error":{"message":...}} (APIs) or {"error":"...","error_description":...} (OAuth).
std::wstring googleError(const std::string& body, DWORD status) {
    Json root;
    if (parseJson(body, root)) {
        if (const Json* e = root.get("error")) {
            if (e->type == Json::Type::Object) {
                const std::string msg = e->str("message");
                if (!msg.empty()) return toWide(msg);
            } else if (e->type == Json::Type::String) {
                const std::string desc = root.str("error_description");
                return toWide(desc.empty() ? e->text : e->text + ": " + desc);
            }
        }
    }
    return L"Google Drive answered with HTTP " + std::to_wstring(status) + L".";
}

// ---- HTTP (WinHTTP) ------------------------------------------------------------------------------

struct HttpResult {
    DWORD status = 0;
    std::string body;
};

// One request. The response body goes to `outFile` when given (and status is 200), else to res.body.
// `cancelled` is polled between reads.
bool http(const wchar_t* method, const std::wstring& url, const std::wstring& headers, const std::string& body,
          HttpResult& res, std::wstring& error, HANDLE outFile = INVALID_HANDLE_VALUE,
          const std::function<bool()>& cancelled = {}) {
    URL_COMPONENTS uc{sizeof(uc)};
    wchar_t host[256] = {}, path[4096] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 4096;
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) {
        error = L"Bad URL.";
        return false;
    }
    std::wstring object(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength) object.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);

    struct Handle {
        HINTERNET h = nullptr;
        ~Handle() { if (h) WinHttpCloseHandle(h); }
    } session, connect, request;
    session.h = WinHttpOpen(L"Wnamp/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                            WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session.h) {
        error = L"Could not start an HTTP session.";
        return false;
    }
    WinHttpSetTimeouts(session.h, 15000, 15000, 30000, 60000);
    connect.h = WinHttpConnect(session.h, host, uc.nPort, 0);
    if (!connect.h) {
        error = L"Could not connect to Google.";
        return false;
    }
    request.h = WinHttpOpenRequest(connect.h, method, object.c_str(), nullptr, WINHTTP_NO_REFERER,
                                   WINHTTP_DEFAULT_ACCEPT_TYPES,
                                   uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!request.h) {
        error = L"Could not create the HTTP request.";
        return false;
    }
    const BOOL sent = WinHttpSendRequest(request.h, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                                         headers.empty() ? 0 : static_cast<DWORD>(-1L),
                                         body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
                                         static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0);
    if (!sent || !WinHttpReceiveResponse(request.h, nullptr)) {
        error = L"Could not reach Google (network error " + std::to_wstring(GetLastError()) + L").";
        return false;
    }
    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &size, WINHTTP_NO_HEADER_INDEX);
    res.status = status;
    const bool toFile = outFile != INVALID_HANDLE_VALUE && status == 200;
    std::vector<char> buf(64 * 1024);
    while (true) {
        if (cancelled && cancelled()) {
            error = L"Cancelled.";
            return false;
        }
        DWORD read = 0;
        if (!WinHttpReadData(request.h, buf.data(), static_cast<DWORD>(buf.size()), &read)) {
            error = L"The download was interrupted (network error " + std::to_wstring(GetLastError()) + L").";
            return false;
        }
        if (read == 0) break;
        if (toFile) {
            DWORD written = 0;
            if (!WriteFile(outFile, buf.data(), read, &written, nullptr) || written != read) {
                error = L"Could not write the downloaded file (disk full?).";
                return false;
            }
        } else if (res.body.size() < 16 * 1024 * 1024) {  // API answers are small; never buffer a song
            res.body.append(buf.data(), read);
        }
    }
    return true;
}

// ---- DPAPI-protected login file -------------------------------------------------------------------

bool protectToFile(const std::wstring& path, const std::string& plain) {
    DATA_BLOB in{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"wnamp-gdrive", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    const std::wstring tmp = path + L".tmp";
    bool ok = false;
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        ok = WriteFile(f, out.pbData, out.cbData, &written, nullptr) && written == out.cbData;
        CloseHandle(f);
    }
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    if (ok) ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

bool unprotectFromFile(const std::wstring& path, std::string& plain) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    std::string data;
    LARGE_INTEGER size{};
    if (GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart < 64 * 1024) {
        data.resize(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        if (!ReadFile(f, data.data(), static_cast<DWORD>(data.size()), &read, nullptr) || read != data.size()) data.clear();
    }
    CloseHandle(f);
    if (data.empty()) return false;
    DATA_BLOB in{static_cast<DWORD>(data.size()), reinterpret_cast<BYTE*>(data.data())};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    plain.assign(reinterpret_cast<const char*>(out.pbData), out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return true;
}

// ---- loopback redirect listener ------------------------------------------------------------------

struct WinsockInit {
    bool ok = false;
    WinsockInit() { WSADATA d; ok = WSAStartup(MAKEWORD(2, 2), &d) == 0; }
    ~WinsockInit() { if (ok) WSACleanup(); }
};

std::string queryParam(const std::string& query, const std::string& name) {
    size_t pos = 0;
    while (pos <= query.size()) {
        size_t amp = query.find('&', pos);
        if (amp == std::string::npos) amp = query.size();
        const std::string pair = query.substr(pos, amp - pos);
        const size_t eq = pair.find('=');
        if (eq != std::string::npos && pair.compare(0, eq, name) == 0) return urlDecode(pair.substr(eq + 1));
        pos = amp + 1;
    }
    return {};
}

void sendPage(SOCKET s, int status, const char* message) {
    const std::string html = std::string("<!doctype html><meta charset=utf-8><title>Wnamp</title>"
                                         "<body style=\"font-family:Segoe UI,sans-serif;margin:3em\"><h2>") +
                             message + "</h2><p>You can close this window and go back to Wnamp.</p>"
                                       "<script>setTimeout(function(){window.close()},1500)</script></body>";
    const std::string reply = "HTTP/1.1 " + std::to_string(status) + (status == 200 ? " OK" : " Not Found") +
                              "\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
                              "Connection: close\r\nContent-Length: " + std::to_string(html.size()) + "\r\n\r\n" + html;
    send(s, reply.data(), static_cast<int>(reply.size()), 0);
}

// ---- sign-in window ------------------------------------------------------------------------------

// Google refuses sign-in inside web views embedded in apps, so the sign-in page has to open in the
// user's real browser, which also has their Google accounts signed in already (they just pick one).
// Chromium browsers can show a page as a small "app" window without tabs or address bar; for those it
// opens like a sign-in popup. Any other browser (e.g. Firefox) gets an ordinary tab.
bool openSignInWindow(const std::wstring& url) {
    wchar_t exe[MAX_PATH * 2] = {};
    DWORD len = MAX_PATH * 2;
    if (SUCCEEDED(AssocQueryStringW(ASSOCF_IS_PROTOCOL, ASSOCSTR_EXECUTABLE, L"https", L"open", exe, &len))) {
        const std::wstring name = lower(fs::path(exe).filename().wstring());
        static const wchar_t* const kAppModeBrowsers[] = {L"chrome.exe", L"msedge.exe", L"brave.exe", L"vivaldi.exe",
                                                          L"chromium.exe"};
        if (std::any_of(std::begin(kAppModeBrowsers), std::end(kAppModeBrowsers),
                        [&](const wchar_t* b) { return name == b; })) {
            std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --app=\"" + url + L"\" --window-size=500,680";
            STARTUPINFOW si{sizeof(si)};
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                return true;
            }
        }
    }
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}

// ---- cache folders ------------------------------------------------------------------------------

// Session folders are "<pid>-<tick>"; nothing else under the cache root is ever deleted.
bool isSessionFolderName(const std::wstring& name) {
    const size_t dash = name.find(L'-');
    if (dash == std::wstring::npos || dash == 0 || dash + 1 >= name.size()) return false;
    return std::all_of(name.begin(), name.end(), [](wchar_t c) { return (c >= L'0' && c <= L'9') || c == L'-'; }) &&
           name.find(L'-', dash + 1) == std::wstring::npos;
}

bool isInside(const std::wstring& path, const std::wstring& dir) {
    if (dir.empty() || path.size() <= dir.size() + 1) return false;
    return CompareStringOrdinal(path.c_str(), static_cast<int>(dir.size()), dir.c_str(), static_cast<int>(dir.size()),
                                TRUE) == CSTR_EQUAL &&
           (path[dir.size()] == L'\\' || path[dir.size()] == L'/');
}

// File extension worth keeping on the cached copy (helps the player recognise the format): letters
// and digits only, at most 5 characters.
std::wstring safeExtension(const std::wstring& name) {
    const size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos || name.size() - dot - 1 > 5 || dot + 1 == name.size()) return {};
    std::wstring ext = name.substr(dot);
    for (size_t i = 1; i < ext.size(); ++i)
        if (!iswalnum(ext[i])) return {};
    return lower(ext);
}

bool fileExists(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

}  // namespace

// =================================================================================================

GoogleDrive::GoogleDrive(std::wstring configDir, std::wstring cacheRoot)
    : storePath_(configDir.empty() ? std::wstring() : configDir + L"\\gdrive.dat"), cacheRoot_(std::move(cacheRoot)) {
    cleanupStaleCaches(cacheRoot_);
}

GoogleDrive::~GoogleDrive() { shutdown(); }

std::wstring GoogleDrive::defaultCacheRoot() {
    std::wstring base;
    PWSTR known = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &known)) && known) base = known;
    if (known) CoTaskMemFree(known);
    return base.empty() ? std::wstring() : base + L"\\wnamp\\drive-cache";
}

// ---- login --------------------------------------------------------------------------------------

void GoogleDrive::setClient(const std::wstring& clientId, const std::wstring& clientSecret) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (clientId != clientId_) {
        const bool hadClient = !clientId_.empty();
        refreshToken_.clear();
        accessToken_.clear();
        accessExpiresTick_ = 0;
        accountName_.clear();
        if (hadClient && !storePath_.empty()) DeleteFileW(storePath_.c_str());  // that login belonged to the old client
    }
    clientId_ = clientId;
    clientSecret_ = clientSecret;
}

bool GoogleDrive::hasClient() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !clientId_.empty() && !clientSecret_.empty();
}

bool GoogleDrive::connected() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !refreshToken_.empty();
}

std::wstring GoogleDrive::accountName() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return accountName_;
}

bool GoogleDrive::loadStored() {
    std::string plain;
    if (storePath_.empty() || !unprotectFromFile(storePath_, plain)) return false;
    // "clientId\nrefreshToken\naccountName"
    const size_t a = plain.find('\n');
    const size_t b = a == std::string::npos ? std::string::npos : plain.find('\n', a + 1);
    if (b == std::string::npos) return false;
    const std::wstring storedClient = toWide(plain.substr(0, a));
    std::string refresh = plain.substr(a + 1, b - a - 1);
    const std::wstring name = toWide(plain.substr(b + 1));
    SecureZeroMemory(plain.data(), plain.size());
    std::lock_guard<std::mutex> lock(mutex_);
    if (storedClient.empty() || storedClient != clientId_ || refresh.empty()) return false;
    refreshToken_ = std::move(refresh);
    accountName_ = name;
    return true;
}

bool GoogleDrive::storeLogin() const {
    std::string plain;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        plain = toUtf8(clientId_) + "\n" + refreshToken_ + "\n" + toUtf8(accountName_);
    }
    const bool ok = !storePath_.empty() && protectToFile(storePath_, plain);
    SecureZeroMemory(plain.data(), plain.size());
    return ok;
}

bool GoogleDrive::exchangeToken(const std::string& form, std::wstring& error, bool& revoked) {
    revoked = false;
    HttpResult res;
    if (!http(L"POST", kTokenUrl, L"Content-Type: application/x-www-form-urlencoded\r\n", form, res, error)) return false;
    Json root;
    if (res.status != 200 || !parseJson(res.body, root)) {
        revoked = res.status == 400 && res.body.find("invalid_grant") != std::string::npos;
        error = revoked ? L"The Google Drive login has expired or was revoked. Connect again in Settings."
                        : googleError(res.body, res.status);
        return false;
    }
    const std::string access = root.str("access_token");
    if (access.empty()) {
        error = L"Google did not return an access token.";
        return false;
    }
    const double expiresIn = root.num("expires_in", 3600);
    std::lock_guard<std::mutex> lock(mutex_);
    accessToken_ = access;
    accessExpiresTick_ = GetTickCount64() + static_cast<ULONGLONG>(std::max(60.0, expiresIn) * 1000.0);
    const std::string refresh = root.str("refresh_token");  // only sent on the first exchange
    if (!refresh.empty()) refreshToken_ = refresh;
    return true;
}

bool GoogleDrive::authorize(std::wstring& error) {
    std::wstring clientId, clientSecret;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        clientId = clientId_;
        clientSecret = clientSecret_;
    }
    if (clientId.empty() || clientSecret.empty()) {
        error = L"This copy of Wnamp was built without Google sign-in (no Google client was configured when it "
                L"was compiled, see README).";
        return false;
    }
    if (authorizing_.exchange(true)) {
        error = L"A Google Drive login is already waiting in the browser.";
        return false;
    }
    struct Busy {
        std::atomic<bool>& flag;
        ~Busy() { flag = false; }
    } busy{authorizing_};
    cancelAuth_ = false;

    WinsockInit winsock;
    if (!winsock.ok) {
        error = L"Could not start networking.";
        return false;
    }
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        error = L"Could not open a local port for the login.";
        return false;
    }
    struct Closer {
        SOCKET s;
        ~Closer() { closesocket(s); }
    } closeListener{listener};
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = 0;  // any free port: Google accepts any port on the loopback address for desktop clients
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);  // loopback only: never reachable from the network
    int addrLen = sizeof(addr);
    if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(listener, 4) != 0 ||
        getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &addrLen) != 0) {
        error = L"Could not open a local port for the login.";
        return false;
    }
    const std::string redirect = "http://127.0.0.1:" + std::to_string(ntohs(addr.sin_port));

    const std::string verifier = randomToken(32);
    const std::string challenge = sha256Base64Url(verifier);
    const std::string state = randomToken(16);
    if (verifier.empty() || challenge.empty() || state.empty()) {
        error = L"Could not create the login request.";
        return false;
    }
    const std::wstring url = std::wstring(kAuthUrl) + L"?response_type=code&client_id=" + urlEncodeW(clientId) +
                             L"&redirect_uri=" + urlEncodeW(toWide(redirect)) + L"&scope=" + urlEncodeW(kScope) +
                             L"&code_challenge=" + toWide(challenge) + L"&code_challenge_method=S256&state=" +
                             toWide(state) + L"&access_type=offline&prompt=consent";
    if (!openSignInWindow(url)) {
        error = L"Could not open the web browser.";
        return false;
    }

    // Wait for the browser to come back with ?code=...&state=... (or ?error=...).
    std::string code, authError;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kAuthTimeoutSec);
    while (code.empty() && authError.empty()) {
        if (cancelAuth_ || shuttingDown_) {
            error = L"The login was cancelled.";
            return false;
        }
        if (std::chrono::steady_clock::now() > deadline) {
            error = L"The login timed out. Click Connect to try again.";
            return false;
        }
        fd_set set;
        FD_ZERO(&set);
        FD_SET(listener, &set);
        timeval tv{0, 250000};
        if (select(0, &set, nullptr, nullptr, &tv) <= 0) continue;
        SOCKET client = accept(listener, nullptr, nullptr);
        if (client == INVALID_SOCKET) continue;
        Closer closeClient{client};
        DWORD recvTimeout = 5000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&recvTimeout), sizeof(recvTimeout));
        std::string request;
        char buf[2048];
        while (request.find("\r\n\r\n") == std::string::npos && request.size() < 16384) {
            const int n = recv(client, buf, sizeof(buf), 0);
            if (n <= 0) break;
            request.append(buf, static_cast<size_t>(n));
        }
        // "GET /?state=...&code=... HTTP/1.1"
        if (request.compare(0, 4, "GET ") != 0) continue;
        const size_t pathEnd = request.find(' ', 4);
        const std::string target = request.substr(4, pathEnd == std::string::npos ? std::string::npos : pathEnd - 4);
        const size_t q = target.find('?');
        const std::string query = q == std::string::npos ? std::string() : target.substr(q + 1);
        if (queryParam(query, "state") != state) {  // favicon requests and strangers
            sendPage(client, 404, "Not found");
            continue;
        }
        code = queryParam(query, "code");
        authError = queryParam(query, "error");
        if (code.empty() && authError.empty()) authError = "no_code";
        sendPage(client, 200, code.empty() ? "Wnamp was not given access to Google Drive."
                                           : "Done! Wnamp is now connected to your Google Drive.");
    }
    if (code.empty()) {
        error = authError == "access_denied" ? L"Access to Google Drive was not granted."
                                             : L"The Google login failed (" + toWide(authError) + L").";
        return false;
    }

    const std::string form = "grant_type=authorization_code&code=" + urlEncode(code) +
                             "&client_id=" + urlEncode(toUtf8(clientId)) +
                             "&client_secret=" + urlEncode(toUtf8(clientSecret)) +
                             "&redirect_uri=" + urlEncode(redirect) + "&code_verifier=" + urlEncode(verifier);
    bool revoked = false;
    if (!exchangeToken(form, error, revoked)) return false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (refreshToken_.empty()) {
            error = L"Google did not return a lasting login. Try Connect again.";
            accessToken_.clear();
            return false;
        }
    }
    fetchAccountName();
    if (!storeLogin()) {
        error = L"Connected, but the login could not be saved; you will need to connect again next time.";
        return true;  // usable for this session
    }
    return true;
}

void GoogleDrive::cancelAuthorize() { cancelAuth_ = true; }

bool GoogleDrive::freshToken(std::wstring& token, std::wstring& error, int minRemainingSec) {
    std::string refresh;
    std::wstring clientId, clientSecret;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (refreshToken_.empty()) {
            error = L"Not connected to Google Drive. Connect in Settings > Google Drive.";
            return false;
        }
        const ULONGLONG now = GetTickCount64();
        if (!accessToken_.empty() && accessExpiresTick_ > now + static_cast<ULONGLONG>(std::max(0, minRemainingSec)) * 1000) {
            token = toWide(accessToken_);
            return true;
        }
        refresh = refreshToken_;
        clientId = clientId_;
        clientSecret = clientSecret_;
    }
    const std::string form = "grant_type=refresh_token&refresh_token=" + urlEncode(refresh) +
                             "&client_id=" + urlEncode(toUtf8(clientId)) +
                             "&client_secret=" + urlEncode(toUtf8(clientSecret));
    bool revoked = false;
    if (!exchangeToken(form, error, revoked)) {
        if (revoked) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (refreshToken_ == refresh) {  // only forget the login that actually failed
                refreshToken_.clear();
                accessToken_.clear();
                if (!storePath_.empty()) DeleteFileW(storePath_.c_str());
            }
        }
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    token = toWide(accessToken_);
    return true;
}

void GoogleDrive::disconnect() {
    cancelAuth_ = true;
    std::string tokenToRevoke;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        tokenToRevoke = refreshToken_;
        refreshToken_.clear();
        accessToken_.clear();
        accessExpiresTick_ = 0;
        accountName_.clear();
    }
    if (!storePath_.empty()) DeleteFileW(storePath_.c_str());
    // Also tell Google, so the access disappears from the account's "Third-party apps" list.
    // Best effort, in the background: the local login is already gone either way.
    if (!tokenToRevoke.empty()) {
        std::thread([token = std::move(tokenToRevoke)] {
            HttpResult res;
            std::wstring ignored;
            http(L"POST", kRevokeUrl, L"Content-Type: application/x-www-form-urlencoded\r\n",
                 "token=" + urlEncode(token), res, ignored);
        }).detach();
    }
}

void GoogleDrive::fetchAccountName() {
    std::string body;
    std::wstring error;
    if (!apiGet(L"/drive/v3/about?fields=user(displayName,emailAddress)", body, error)) return;
    Json root;
    if (!parseJson(body, root)) return;
    const Json* user = root.get("user");
    if (!user) return;
    const std::wstring name = toWide(user->str("displayName"));
    const std::wstring email = toWide(user->str("emailAddress"));
    std::lock_guard<std::mutex> lock(mutex_);
    accountName_ = name.empty() ? email : (email.empty() ? name : name + L" (" + email + L")");
}

// ---- Drive API ------------------------------------------------------------------------------------

bool GoogleDrive::apiGet(const std::wstring& pathAndQuery, std::string& body, std::wstring& error) {
    std::wstring token;
    if (!freshToken(token, error)) return false;
    HttpResult res;
    if (!http(L"GET", std::wstring(kApiBase) + pathAndQuery, L"Authorization: Bearer " + token + L"\r\n", {}, res, error))
        return false;
    if (res.status != 200) {
        error = googleError(res.body, res.status);
        return false;
    }
    body = std::move(res.body);
    return true;
}

bool GoogleDrive::listQuery(const std::wstring& query, const std::wstring& orderBy, const std::wstring& pageToken,
                            Listing& out, std::wstring& error) {
    std::wstring path = L"/drive/v3/files?q=" + urlEncodeW(query) +
                        L"&fields=" + urlEncodeW(L"nextPageToken,files(id,name,mimeType,size)") +
                        L"&pageSize=200&supportsAllDrives=true&includeItemsFromAllDrives=true";
    if (!orderBy.empty()) path += L"&orderBy=" + urlEncodeW(orderBy);
    if (!pageToken.empty()) path += L"&pageToken=" + urlEncodeW(pageToken);
    std::string body;
    if (!apiGet(path, body, error)) return false;
    out = Listing{};
    if (!parseListing(body, out)) {
        error = L"Google Drive sent an answer the player could not read.";
        return false;
    }
    return true;
}

bool GoogleDrive::listFolder(const std::wstring& folderId, const std::wstring& pageToken, Listing& out,
                             std::wstring& error) {
    const std::wstring query = folderId == kSharedWithMe
                                   ? std::wstring(L"sharedWithMe = true and trashed = false")
                                   : L"'" + escapeQueryLiteral(folderId.empty() ? kMyDrive : folderId) +
                                         L"' in parents and trashed = false";
    return listQuery(query, L"folder,name_natural", pageToken, out, error);
}

bool GoogleDrive::searchAudio(const std::wstring& text, const std::wstring& pageToken, Listing& out,
                              std::wstring& error) {
    const std::wstring query = L"name contains '" + escapeQueryLiteral(text) + L"' and trashed = false and mimeType != '" +
                               kFolderMime + L"'";
    if (!listQuery(query, L"name_natural", pageToken, out, error)) return false;
    out.files.erase(std::remove_if(out.files.begin(), out.files.end(), [](const File& f) { return f.folder; }),
                    out.files.end());
    return true;
}

bool GoogleDrive::getFile(const std::wstring& fileId, File& out, std::wstring& error) {
    std::string body;
    if (!apiGet(L"/drive/v3/files/" + urlEncodeW(fileId) + L"?fields=id,name,mimeType,size&supportsAllDrives=true", body,
                error))
        return false;
    Json root;
    if (!parseJson(body, root) || root.type != Json::Type::Object) {
        error = L"Google Drive sent an answer the player could not read.";
        return false;
    }
    out.id = toWide(root.str("id"));
    out.name = toWide(root.str("name"));
    out.mimeType = toWide(root.str("mimeType"));
    out.size = static_cast<long long>(root.num("size", -1));
    out.folder = out.mimeType == kFolderMime;
    return true;
}

// ---- cache ----------------------------------------------------------------------------------------

bool GoogleDrive::ensureSessionDir(std::wstring& error) {
    // cacheMutex_ held by the caller.
    if (!sessionDir_.empty()) return true;
    if (cacheRoot_.empty()) {
        error = L"No folder is available for the Google Drive cache.";
        return false;
    }
    std::error_code ec;
    fs::create_directories(cacheRoot_, ec);
    const std::wstring dir = cacheRoot_ + L"\\" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                             std::to_wstring(GetTickCount64());
    if (!CreateDirectoryW(dir.c_str(), nullptr)) {
        error = L"Could not create the Google Drive cache folder.";
        return false;
    }
    // Held open (and not shareable for deletion) while this player runs: a starting player that finds
    // it can delete the lock knows this folder's owner is gone. The OS closes and deletes it on exit or crash.
    lockFile_ = CreateFileW((dir + L"\\" + kLockName).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (lockFile_ == INVALID_HANDLE_VALUE) {
        RemoveDirectoryW(dir.c_str());
        error = L"Could not create the Google Drive cache folder.";
        return false;
    }
    sessionDir_ = dir;
    return true;
}

bool GoogleDrive::download(const std::wstring& fileId, std::wstring& localPath, std::wstring& error,
                           const std::atomic<bool>* cancel) {
    if (fileId.empty() || fileId.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) {
        error = L"Not a Google Drive file id.";
        return false;
    }
    auto cancelled = [this, cancel] { return shuttingDown_.load() || (cancel && cancel->load()); };
    // One download per file at a time; a second request for the same file waits for the first.
    while (true) {
        {
            std::lock_guard<std::mutex> lock(cacheMutex_);
            if (shuttingDown_) {
                error = L"The player is closing.";
                return false;
            }
            auto it = cachedById_.find(fileId);
            if (it != cachedById_.end() && fileExists(it->second)) {
                localPath = it->second;
                return true;
            }
            if (!downloading_.count(fileId)) {
                if (!ensureSessionDir(error)) return false;
                downloading_.insert(fileId);
                break;
            }
        }
        if (cancelled()) {
            error = L"Cancelled.";
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    struct Done {
        GoogleDrive* self;
        std::wstring id;
        ~Done() {
            std::lock_guard<std::mutex> lock(self->cacheMutex_);
            self->downloading_.erase(id);
        }
    } done{this, fileId};

    File meta;
    if (!getFile(fileId, meta, error)) return false;
    if (meta.folder) {
        error = L"That is a folder, not a song.";
        return false;
    }
    std::wstring dir;
    {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        dir = sessionDir_;
    }
    const std::wstring finalPath = dir + L"\\" + fileId + safeExtension(meta.name);
    const std::wstring partPath = finalPath + L".part";

    std::wstring token;
    if (!freshToken(token, error, 300)) return false;
    HANDLE f = CreateFileW(partPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = L"Could not create a file in the Google Drive cache folder.";
        return false;
    }
    HttpResult res;
    const bool ok = http(L"GET",
                         std::wstring(kApiBase) + L"/drive/v3/files/" + urlEncodeW(fileId) +
                             L"?alt=media&supportsAllDrives=true",
                         L"Authorization: Bearer " + token + L"\r\n", {}, res, error, f, cancelled);
    CloseHandle(f);
    if (!ok || res.status != 200) {
        if (ok) error = googleError(res.body, res.status);
        DeleteFileW(partPath.c_str());
        return false;
    }
    if (!MoveFileExW(partPath.c_str(), finalPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(partPath.c_str());
        error = L"Could not finish the downloaded file.";
        return false;
    }
    std::lock_guard<std::mutex> lock(cacheMutex_);
    if (shuttingDown_) {  // shutdown() ran meanwhile: do not leave the file behind
        DeleteFileW(finalPath.c_str());
        error = L"The player is closing.";
        return false;
    }
    cachedById_[fileId] = finalPath;
    localPath = finalPath;
    return true;
}

bool GoogleDrive::cachedPath(const std::wstring& fileId, std::wstring& localPath) const {
    std::lock_guard<std::mutex> lock(cacheMutex_);
    auto it = cachedById_.find(fileId);
    if (it == cachedById_.end() || !fileExists(it->second)) return false;
    localPath = it->second;
    return true;
}

void GoogleDrive::release(const std::wstring& localPath) {
    std::lock_guard<std::mutex> lock(cacheMutex_);
    if (!isInside(localPath, sessionDir_)) return;  // never touch files outside this session's cache
    for (auto it = cachedById_.begin(); it != cachedById_.end(); ++it) {
        if (CompareStringOrdinal(it->second.c_str(), -1, localPath.c_str(), -1, TRUE) == CSTR_EQUAL) {
            cachedById_.erase(it);
            break;
        }
    }
    if (!DeleteFileW(localPath.c_str()) && fileExists(localPath)) pendingDelete_.push_back(localPath);
    retryPendingDeletes();
}

void GoogleDrive::retryPendingDeletes() {
    // cacheMutex_ held by the caller.
    pendingDelete_.erase(std::remove_if(pendingDelete_.begin(), pendingDelete_.end(),
                                        [](const std::wstring& path) {
                                            return DeleteFileW(path.c_str()) || !fileExists(path);
                                        }),
                         pendingDelete_.end());
}

void GoogleDrive::clearCache() {
    std::lock_guard<std::mutex> lock(cacheMutex_);
    retryPendingDeletes();
    for (const auto& entry : cachedById_)
        if (isInside(entry.second, sessionDir_)) DeleteFileW(entry.second.c_str());
    cachedById_.clear();
}

void GoogleDrive::shutdown() {
    shuttingDown_ = true;
    cancelAuth_ = true;
    std::lock_guard<std::mutex> lock(cacheMutex_);
    cachedById_.clear();
    pendingDelete_.clear();  // the whole folder goes below
    if (lockFile_ != INVALID_HANDLE_VALUE) {
        CloseHandle(lockFile_);  // FILE_FLAG_DELETE_ON_CLOSE removes the lock file
        lockFile_ = INVALID_HANDLE_VALUE;
    }
    if (!sessionDir_.empty() && isInside(sessionDir_, cacheRoot_)) {
        std::error_code ec;
        fs::remove_all(sessionDir_, ec);  // a file still open (playing) stays; the next start removes it
    }
    sessionDir_.clear();
}

std::wstring GoogleDrive::sessionCacheDir() const {
    std::lock_guard<std::mutex> lock(cacheMutex_);
    return sessionDir_;
}

int GoogleDrive::cleanupStaleCaches(const std::wstring& cacheRoot) {
    if (cacheRoot.empty()) return 0;
    std::error_code ec;
    if (!fs::is_directory(cacheRoot, ec)) return 0;
    int removed = 0;
    std::vector<fs::path> stale;
    for (fs::directory_iterator it(cacheRoot, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entryEc;
        if (!it->is_directory(entryEc)) continue;
        const std::wstring name = it->path().filename().wstring();
        if (!isSessionFolderName(name)) continue;  // not ours: leave it alone
        const std::wstring lockPath = (it->path() / kLockName).wstring();
        // A running player holds its lock file open without delete sharing, so this fails for it.
        if (fileExists(lockPath) && !DeleteFileW(lockPath.c_str())) continue;
        stale.push_back(it->path());
    }
    for (const fs::path& dir : stale) {
        std::error_code rmEc;
        fs::remove_all(dir, rmEc);
        if (!rmEc) ++removed;
    }
    return removed;
}

// ---- helpers ----------------------------------------------------------------------------------------

bool GoogleDrive::isDriveUri(const std::wstring& text) { return text.size() > 7 && text.compare(0, 7, L"gdrive:") == 0; }

std::wstring GoogleDrive::makeUri(const std::wstring& fileId) { return L"gdrive:" + fileId; }

std::wstring GoogleDrive::fileIdFromUri(const std::wstring& uri) {
    return isDriveUri(uri) ? uri.substr(7) : std::wstring();
}

bool GoogleDrive::isAudio(const std::wstring& name, const std::wstring& mimeType) {
    const std::wstring mime = lower(mimeType);
    if (mime.rfind(L"audio/", 0) == 0 || mime == L"application/ogg") return true;
    if (mime.rfind(L"application/vnd.google-apps.", 0) == 0 || mime.rfind(L"video/", 0) == 0 ||
        mime.rfind(L"image/", 0) == 0 || mime.rfind(L"text/", 0) == 0)
        return false;
    static const wchar_t* const kExts[] = {L".mp3", L".flac", L".ogg", L".oga", L".opus", L".m4a", L".aac",
                                           L".wav", L".wma", L".aif", L".aiff", L".ape", L".wv",  L".mpc", L".mka"};
    const std::wstring ext = safeExtension(name);
    return std::any_of(std::begin(kExts), std::end(kExts), [&](const wchar_t* e) { return ext == e; });
}

std::wstring GoogleDrive::escapeQueryLiteral(const std::wstring& text) {
    std::wstring out;
    for (wchar_t c : text) {
        if (c == L'\\' || c == L'\'') out += L'\\';
        out += c;
    }
    return out;
}

bool GoogleDrive::parseListing(const std::string& json, Listing& out) {
    Json root;
    if (!parseJson(json, root) || root.type != Json::Type::Object) return false;
    out.nextPageToken = toWide(root.str("nextPageToken"));
    const Json* files = root.get("files");
    if (!files) return true;
    if (files->type != Json::Type::Array) return false;
    for (const Json& item : files->items) {
        if (item.type != Json::Type::Object) continue;
        File f;
        f.id = toWide(item.str("id"));
        f.name = toWide(item.str("name"));
        f.mimeType = toWide(item.str("mimeType"));
        f.size = static_cast<long long>(item.num("size", -1));
        f.folder = f.mimeType == kFolderMime;
        if (f.id.empty()) continue;
        if (f.folder || isAudio(f.name, f.mimeType)) out.files.push_back(std::move(f));
    }
    return true;
}

}  // namespace gdrive
