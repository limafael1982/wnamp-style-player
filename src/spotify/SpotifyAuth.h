#pragma once
#include <windows.h>

#include <mutex>
#include <string>

// Spotify login for the player: OAuth 2.0 Authorization Code + PKCE through the user's
// browser. The player never sees the Spotify username or password; it keeps only a refresh
// token, encrypted with the Windows user's DPAPI key, and short-lived access tokens in memory.
//
// Why not username/password: the GStreamer Spotify source (gst-plugins-rs "spotifyaudiosrc")
// only accepts an access token with the 'streaming' scope, and Spotify no longer accepts
// password logins from third-party clients.
//
// Every method that touches the network or waits for the browser is BLOCKING: call it from a
// worker thread (MainWindow::runAsync). Methods are thread-safe.
namespace spotify {

constexpr int kRedirectPort = 8898;
// The exact redirect URI the user must register in their Spotify developer app.
std::wstring redirectUri();

class Auth {
public:
    // `storePath`: file that holds the encrypted refresh token (e.g. %APPDATA%\wnamp\spotify.dat).
    explicit Auth(std::wstring storePath);

    // A refresh token is only valid for the Client ID that created it; changing the ID signs out.
    void setClientId(const std::wstring& clientId);
    std::wstring clientId() const;

    // A redirect URI is registered per Client ID, so a Client ID that belongs to another app only
    // accepts the URI registered for it. Defaults to http://127.0.0.1:8898/callback.
    void setRedirect(int port, std::wstring path);
    std::wstring redirectUri() const;

    // A confidential client (one that has a secret) must send it when exchanging the code.
    void setClientSecret(const std::wstring& secret);

    bool connected() const;            // a stored login exists (it may still need a refresh)
    std::wstring displayName() const;  // account name shown in Settings, may be empty

    bool loadStored();                         // reads the encrypted refresh token; true if usable
    bool authorize(std::wstring& error);       // opens the browser, waits for approval (up to 3 min)
    // Access token with at least `minRemainingSec` of life left, refreshing it if needed.
    bool freshToken(std::wstring& token, std::wstring& error, int minRemainingSec = 120);
    void disconnect();                         // forgets the login and deletes the stored token

private:
    bool exchange(const std::string& form, std::wstring& error, bool& revoked);
    void fetchDisplayName();
    bool storeRefreshToken() const;

    std::wstring storePath_;
    mutable std::mutex mutex_;
    std::wstring clientId_;
    std::wstring clientSecret_;
    int redirectPort_ = kRedirectPort;
    std::wstring redirectPath_ = L"/callback";
    std::string refreshToken_;
    std::string accessToken_;
    ULONGLONG accessExpiresTick_ = 0;
    std::wstring displayName_;
    bool authorizing_ = false;
};

}  // namespace spotify
