#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <bcrypt.h>
#include <shellapi.h>
#include <wincrypt.h>

#include <dpapi.h>

#include "spotify/SpotifyAuth.h"

#include <cctype>
#include <cstdlib>

#include "net/Http.h"
#include "net/Json.h"
#include "spotify/Text.h"

namespace spotify {
namespace {

constexpr wchar_t kAuthorizeUrl[] = L"https://accounts.spotify.com/authorize";
constexpr wchar_t kTokenUrl[] = L"https://accounts.spotify.com/api/token";
constexpr wchar_t kMeUrl[] = L"https://api.spotify.com/v1/me";
// 'streaming' is what the GStreamer Spotify source needs; user-read-private lets Spotify tell us
// whether the account is Premium (the source reports a clear error otherwise).
constexpr char kScope[] = "streaming user-read-private user-read-email user-library-read user-library-modify user-follow-read user-follow-modify playlist-read-private playlist-read-collaborative";
constexpr ULONGLONG kLoginTimeoutMs = 180000;

std::string urlDecode(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '+') {
            out += ' ';
        } else if (text[i] == '%' && i + 2 < text.size() && std::isxdigit((unsigned char)text[i + 1]) &&
                   std::isxdigit((unsigned char)text[i + 2])) {
            out += char(std::strtol(text.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else {
            out += text[i];
        }
    }
    return out;
}

// Standard base64 (with '+', '/' and padding), as the token endpoint's Basic auth requires.
std::string base64Std(const std::string& input) {
    static const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    for (; i + 2 < input.size(); i += 3) {
        const unsigned v = (static_cast<unsigned char>(input[i]) << 16) |
                           (static_cast<unsigned char>(input[i + 1]) << 8) |
                           static_cast<unsigned char>(input[i + 2]);
        out += alphabet[(v >> 18) & 63];
        out += alphabet[(v >> 12) & 63];
        out += alphabet[(v >> 6) & 63];
        out += alphabet[v & 63];
    }
    const size_t rest = input.size() - i;
    if (rest == 1) {
        const unsigned v = static_cast<unsigned char>(input[i]) << 16;
        out += alphabet[(v >> 18) & 63];
        out += alphabet[(v >> 12) & 63];
        out += "==";
    } else if (rest == 2) {
        const unsigned v = (static_cast<unsigned char>(input[i]) << 16) |
                           (static_cast<unsigned char>(input[i + 1]) << 8);
        out += alphabet[(v >> 18) & 63];
        out += alphabet[(v >> 12) & 63];
        out += alphabet[(v >> 6) & 63];
        out += '=';
    }
    return out;
}

std::string base64Url(const unsigned char* data, size_t len) {
    static const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    for (size_t i = 0; i < len; i += 3) {
        const unsigned v = (unsigned(data[i]) << 16) | (i + 1 < len ? unsigned(data[i + 1]) << 8 : 0) |
                           (i + 2 < len ? unsigned(data[i + 2]) : 0);
        out += alphabet[(v >> 18) & 63];
        out += alphabet[(v >> 12) & 63];
        if (i + 1 < len) out += alphabet[(v >> 6) & 63];
        if (i + 2 < len) out += alphabet[v & 63];
    }
    return out;  // unpadded, as PKCE requires
}

// n random characters from the 64-character URL-safe alphabet (valid for a PKCE verifier and state).
bool randomToken(size_t n, std::string& out) {
    static const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string bytes(n, '\0');
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(bytes.data()), ULONG(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return false;
    out.clear();
    for (const unsigned char b : bytes) out += alphabet[b & 63];
    return true;
}

bool sha256(const std::string& input, unsigned char out[32]) {
    return BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                      reinterpret_cast<PUCHAR>(const_cast<char*>(input.data())), ULONG(input.size()), out, 32) == 0;
}

// --- loopback listener that receives the browser redirect --------------------

class Listener {
public:
    ~Listener() {
        if (socket_ != INVALID_SOCKET) closesocket(socket_);
        if (started_) WSACleanup();
    }

    bool open(int port, const std::wstring& path, std::wstring& error) {
        port_ = port;
        path_ = toUtf8(path);
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { error = L"Could not start Winsock."; return false; }
        started_ = true;
        socket_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (socket_ == INVALID_SOCKET) { error = L"Could not create a local socket."; return false; }
        const BOOL exclusive = TRUE;
        setsockopt(socket_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive),
                   sizeof(exclusive));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(u_short(port_));
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);  // loopback only: never reachable from the network
        if (bind(socket_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(socket_, 4) != 0) {
            error = L"Local port " + std::to_wstring(port_) + L" is busy. Close the program using it and retry.";
            return false;
        }
        return true;
    }

    // Waits for the browser to hit /callback. Returns the authorization code.
    bool waitForCode(const std::string& expectedState, std::string& code, std::wstring& error) {
        const ULONGLONG deadline = GetTickCount64() + kLoginTimeoutMs;
        for (;;) {
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) { error = L"Timed out waiting for the Spotify login in the browser."; return false; }
            const ULONGLONG remaining = deadline - now;
            fd_set readSet;
            FD_ZERO(&readSet);
            FD_SET(socket_, &readSet);
            timeval tv{long(remaining / 1000), long((remaining % 1000) * 1000)};
            if (select(0, &readSet, nullptr, nullptr, &tv) <= 0) continue;  // loop re-checks the deadline

            SOCKET client = accept(socket_, nullptr, nullptr);
            if (client == INVALID_SOCKET) continue;
            const DWORD recvTimeoutMs = 3000;
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&recvTimeoutMs),
                       sizeof(recvTimeoutMs));
            char buf[8192];
            const int n = recv(client, buf, sizeof(buf) - 1, 0);
            if (n <= 0) { closesocket(client); continue; }  // idle pre-connect from the browser
            const std::string request(buf, size_t(n));

            // "GET /callback?code=...&state=... HTTP/1.1"
            const size_t pathStart = request.find(' ');
            const size_t pathEnd = pathStart == std::string::npos ? pathStart : request.find(' ', pathStart + 1);
            if (pathStart == std::string::npos || pathEnd == std::string::npos) { closesocket(client); continue; }
            const std::string target = request.substr(pathStart + 1, pathEnd - pathStart - 1);
            if (target.rfind(path_, 0) != 0) {
                reply(client, "404 Not Found", "Not found.");
                closesocket(client);
                continue;  // e.g. /favicon.ico
            }

            std::string gotCode, gotState, gotError;
            const size_t q = target.find('?');
            if (q != std::string::npos) {
                const std::string query = target.substr(q + 1);
                for (size_t pos = 0; pos <= query.size();) {
                    size_t amp = query.find('&', pos);
                    if (amp == std::string::npos) amp = query.size();
                    const std::string pair = query.substr(pos, amp - pos);
                    const size_t eq = pair.find('=');
                    if (eq != std::string::npos) {
                        const std::string key = pair.substr(0, eq), value = urlDecode(pair.substr(eq + 1));
                        if (key == "code") gotCode = value;
                        else if (key == "state") gotState = value;
                        else if (key == "error") gotError = value;
                    }
                    pos = amp + 1;
                }
            }
            const bool ok = gotError.empty() && !gotCode.empty() && gotState == expectedState;
            reply(client, ok ? "200 OK" : "400 Bad Request",
                  ok ? "Wnamp is now connected to Spotify. You can close this tab."
                     : "Spotify login failed or was cancelled. You can close this tab and try again in Wnamp.");
            closesocket(client);
            if (!gotError.empty()) { error = L"Spotify login was cancelled (" + fromUtf8(gotError) + L")."; return false; }
            if (gotState != expectedState) { error = L"Spotify login failed: unexpected response (state mismatch)."; return false; }
            if (gotCode.empty()) { error = L"Spotify login failed: no authorization code received."; return false; }
            code = gotCode;
            return true;
        }
    }

private:
    static void reply(SOCKET client, const char* status, const std::string& message) {
        const std::string body = "<!doctype html><meta charset=utf-8><title>Wnamp</title>"
                                 "<body style=\"font-family:Segoe UI,sans-serif;margin:3em\"><p>" +
                                 message + "</p></body>";
        const std::string response = std::string("HTTP/1.1 ") + status +
                                     "\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\n"
                                     "Cache-Control: no-store\r\nContent-Length: " +
                                     std::to_string(body.size()) + "\r\n\r\n" + body;
        send(client, response.data(), int(response.size()), 0);
    }

    SOCKET socket_ = INVALID_SOCKET;
    int port_ = kRedirectPort;
    std::string path_ = "/callback";
    bool started_ = false;
};

}  // namespace

std::wstring redirectUri() { return L"http://127.0.0.1:" + std::to_wstring(kRedirectPort) + L"/callback"; }

Auth::Auth(std::wstring storePath) : storePath_(std::move(storePath)) {}

void Auth::setRedirect(int port, std::wstring path) {
    std::lock_guard<std::mutex> lk(mutex_);
    redirectPort_ = port;
    redirectPath_ = std::move(path);
}

std::wstring Auth::redirectUri() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return L"http://127.0.0.1:" + std::to_wstring(redirectPort_) + redirectPath_;
}

void Auth::setClientSecret(const std::wstring& secret) {
    std::lock_guard<std::mutex> lk(mutex_);
    clientSecret_ = secret;
}

void Auth::setClientId(const std::wstring& clientId) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        changed = !clientId_.empty() && clientId_ != clientId;
        clientId_ = clientId;
    }
    if (changed) disconnect();  // the refresh token belongs to the old Client ID
}

std::wstring Auth::clientId() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return clientId_;
}

bool Auth::connected() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return !refreshToken_.empty();
}

std::wstring Auth::displayName() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return displayName_;
}

bool Auth::storeRefreshToken() const {
    std::string plain;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        plain = toUtf8(clientId_) + "\n" + refreshToken_;
    }
    DATA_BLOB in{DWORD(plain.size()), reinterpret_cast<BYTE*>(plain.data())}, out{};
    if (!CryptProtectData(&in, L"wnamp-spotify", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return false;
    const std::wstring tmp = storePath_ + L".tmp";
    HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool ok = file != INVALID_HANDLE_VALUE;
    if (ok) {
        DWORD written = 0;
        ok = WriteFile(file, out.pbData, out.cbData, &written, nullptr) && written == out.cbData &&
             FlushFileBuffers(file);
        CloseHandle(file);
    }
    LocalFree(out.pbData);
    SecureZeroMemory(plain.data(), plain.size());
    if (ok) ok = MoveFileExW(tmp.c_str(), storePath_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

bool Auth::loadStored() {
    HANDLE file = CreateFileW(storePath_.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    std::string blob;
    if (GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 16)) {
        blob.resize(size_t(size.QuadPart));
        DWORD got = 0;
        if (!ReadFile(file, blob.data(), DWORD(blob.size()), &got, nullptr) || got != blob.size()) blob.clear();
    }
    CloseHandle(file);
    if (blob.empty()) return false;

    DATA_BLOB in{DWORD(blob.size()), reinterpret_cast<BYTE*>(blob.data())}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    std::string plain(reinterpret_cast<char*>(out.pbData), out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);

    const size_t nl = plain.find('\n');
    bool ok = false;
    if (nl != std::string::npos) {
        std::lock_guard<std::mutex> lk(mutex_);
        if (fromUtf8(plain.substr(0, nl)) == clientId_ && nl + 1 < plain.size()) {
            refreshToken_ = plain.substr(nl + 1);
            ok = true;
        }
    }
    SecureZeroMemory(plain.data(), plain.size());
    if (!ok) DeleteFileW(storePath_.c_str());  // stale: belongs to another Client ID or is corrupt
    return ok;
}

void Auth::disconnect() {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        refreshToken_.clear();
        accessToken_.clear();
        accessExpiresTick_ = 0;
        displayName_.clear();
    }
    DeleteFileW(storePath_.c_str());
}

// POSTs to the token endpoint and stores the resulting tokens. `revoked` is set when Spotify
// says the refresh token is no longer valid (the user removed the app's access).
bool Auth::exchange(const std::string& form, std::wstring& error, bool& revoked) {
    revoked = false;
    std::wstring basic;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (!clientSecret_.empty() && !clientId_.empty())
            basic = L"Authorization: Basic " +
                    fromUtf8(base64Std(toUtf8(clientId_) + ":" + toUtf8(clientSecret_))) + L"\r\n";
    }
    net::HttpResponse response;
    if (!net::httpRequest(L"POST", kTokenUrl,
                          L"Content-Type: application/x-www-form-urlencoded\r\n" + basic, form, response)) {
        error = L"Could not reach accounts.spotify.com (network?).";
        return false;
    }
    net::JsonValue root;
    net::JsonParser parser(response.body);
    const bool parsed = parser.parseValue(root) && root.kind == net::JsonValue::Object;
    if (response.status != 200 || !parsed) {
        std::string reason = parsed ? root.getString("error_description") : std::string();
        if (parsed && reason.empty()) reason = root.getString("error");
        revoked = parsed && root.getString("error") == "invalid_grant";
        error = L"Spotify refused the login (HTTP " + std::to_wstring(response.status) + L")" +
                (reason.empty() ? L"." : L": " + fromUtf8(reason));
        return false;
    }
    const std::string access = root.getString("access_token");
    if (access.empty()) { error = L"Spotify returned no access token."; return false; }
    const std::string refresh = root.getString("refresh_token");
    const long long expiresIn = root.getInt("expires_in", 3600);
    net::logNet(L"Spotify token granted, scope: " + fromUtf8(root.getString("scope")));  // never the token itself
    {
        std::lock_guard<std::mutex> lk(mutex_);
        accessToken_ = access;
        accessExpiresTick_ = GetTickCount64() + ULONGLONG(expiresIn) * 1000;
        if (!refresh.empty()) refreshToken_ = refresh;  // a refresh response may omit it: keep the old one
    }
    return true;
}

void Auth::fetchDisplayName() {
    std::string token;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        token = accessToken_;
    }
    net::HttpResponse response;
    if (!net::httpRequest(L"GET", kMeUrl, L"Authorization: Bearer " + fromUtf8(token) + L"\r\n", {}, response) ||
        response.status != 200)
        return;
    net::JsonValue root;
    net::JsonParser parser(response.body);
    if (!parser.parseValue(root)) return;
    std::string name = root.getString("display_name");
    if (name.empty()) name = root.getString("id");
    std::lock_guard<std::mutex> lk(mutex_);
    displayName_ = fromUtf8(name);
}

bool Auth::authorize(std::wstring& error) {
    std::wstring clientId;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (clientId_.empty()) { error = L"Enter your Spotify Client ID first."; return false; }
        if (authorizing_) { error = L"A Spotify login is already in progress."; return false; }
        authorizing_ = true;
        clientId = clientId_;
    }
    struct Reset {
        Auth& self;
        ~Reset() {
            std::lock_guard<std::mutex> lk(self.mutex_);
            self.authorizing_ = false;
        }
    } reset{*this};

    std::string verifier, state;
    unsigned char digest[32];
    if (!randomToken(64, verifier) || !randomToken(24, state) || !sha256(verifier, digest)) {
        error = L"Could not generate secure random data.";
        return false;
    }

    // Start listening BEFORE the browser opens so the redirect can never arrive too early.
    Listener listener;
    if (!listener.open(redirectPort_, redirectPath_, error)) return false;

    const std::wstring url = std::wstring(kAuthorizeUrl) + L"?response_type=code&client_id=" +
                             fromUtf8(urlEncode(toUtf8(clientId))) + L"&scope=" + fromUtf8(urlEncode(kScope)) +
                             L"&redirect_uri=" + fromUtf8(urlEncode(toUtf8(redirectUri()))) + L"&state=" +
                             fromUtf8(state) + L"&code_challenge_method=S256&code_challenge=" +
                             fromUtf8(base64Url(digest, sizeof(digest)));
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
        error = L"Could not open the web browser.";
        return false;
    }

    std::string code;
    if (!listener.waitForCode(state, code, error)) return false;

    const std::string form = "grant_type=authorization_code&code=" + urlEncode(code) +
                             "&redirect_uri=" + urlEncode(toUtf8(redirectUri())) +
                             "&client_id=" + urlEncode(toUtf8(clientId)) + "&code_verifier=" + verifier;
    bool revoked = false;
    if (!exchange(form, error, revoked)) return false;
    if (!storeRefreshToken()) error = L"Connected, but the login could not be saved; you will need to log in again next time.";
    else error.clear();
    fetchDisplayName();
    return true;
}

bool Auth::freshToken(std::wstring& token, std::wstring& error, int minRemainingSec) {
    std::string refresh;
    std::wstring clientId;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (refreshToken_.empty()) { error = L"Not connected to Spotify. Connect in Settings > Spotify."; return false; }
        if (!accessToken_.empty() && GetTickCount64() + ULONGLONG(minRemainingSec) * 1000 < accessExpiresTick_) {
            token = fromUtf8(accessToken_);
            return true;
        }
        refresh = refreshToken_;
        clientId = clientId_;
    }
    const std::string form = "grant_type=refresh_token&refresh_token=" + urlEncode(refresh) +
                             "&client_id=" + urlEncode(toUtf8(clientId));
    bool revoked = false;
    if (!exchange(form, error, revoked)) {
        if (revoked) {
            disconnect();
            error = L"The Spotify login expired or was revoked. Connect again in Settings > Spotify.";
        }
        return false;
    }
    storeRefreshToken();  // Spotify may have rotated the refresh token
    std::lock_guard<std::mutex> lk(mutex_);
    token = fromUtf8(accessToken_);
    return true;
}

}  // namespace spotify
