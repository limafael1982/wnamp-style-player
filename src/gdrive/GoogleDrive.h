#pragma once
#include <windows.h>

#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

// Google Drive for the player, self-contained: login, Drive API calls, and the local download cache.
// It has its own HTTP (WinHTTP), JSON and OAuth code and shares nothing with the rest of the app.
//
// Login: OAuth 2.0 for desktop apps (Authorization Code + PKCE) in the user's browser, with a
// loopback redirect to http://127.0.0.1:<random port>/. The player never sees the Google password.
// Only the refresh token is kept, encrypted with the Windows user's DPAPI key, in
// %APPDATA%\wnamp\gdrive.dat. Scope: drive.readonly (the player only reads files).
//
// Cache: songs are downloaded to %LOCALAPPDATA%\wnamp\drive-cache\<session>\ and played from there.
// The cache is temporary and is deleted
//   - when the player exits (shutdown(), also called by the destructor),
//   - when the next player starts, if a previous run crashed or was killed (in the constructor),
//   - per file, as soon as the player no longer needs it (release()).
// Each running player has its own session folder, held open by a lock file, so one player never
// deletes another one's files. Only downloaded songs are deleted: the login is kept.
//
// Every method that touches the network or waits for the browser is BLOCKING: call it from a
// worker thread. All methods are thread-safe.
namespace gdrive {

// A Drive file or folder as listed by the API.
struct File {
    std::wstring id;
    std::wstring name;
    std::wstring mimeType;
    long long size = -1;  // bytes; -1 for folders and unknown
    bool folder = false;
};

// One page of a listing. `nextPageToken` is empty on the last page.
struct Listing {
    std::vector<File> files;
    std::wstring nextPageToken;
};

class GoogleDrive {
public:
    // Special folder ids for listFolder().
    static constexpr const wchar_t* kMyDrive = L"root";
    static constexpr const wchar_t* kSharedWithMe = L"sharedWithMe";

    // `configDir`: where gdrive.dat (the encrypted login) lives, e.g. %APPDATA%\wnamp.
    // `cacheRoot`: parent of the per-session cache folders, e.g. %LOCALAPPDATA%\wnamp\drive-cache.
    // Deletes cache folders left behind by players that are no longer running.
    GoogleDrive(std::wstring configDir, std::wstring cacheRoot);
    ~GoogleDrive();  // shutdown()
    GoogleDrive(const GoogleDrive&) = delete;
    GoogleDrive& operator=(const GoogleDrive&) = delete;

    // ---- login ------------------------------------------------------------------------------
    // The OAuth client (type "Desktop app") to sign in through: the one built into Wnamp or the user's own.
    // Google requires the secret for desktop clients but does not treat it as confidential. A login only works with
    // the client that created it, so changing the Client ID signs out.
    void setClient(const std::wstring& clientId, const std::wstring& clientSecret);
    bool hasClient() const;
    bool connected() const;          // a stored login exists (it may still need a refresh)
    std::wstring accountName() const;  // "Name (email)" once known, may be empty

    bool loadStored();                    // reads the encrypted login; true if it is usable
    bool authorize(std::wstring& error);  // opens the browser and waits for approval (up to 3 min)
    void cancelAuthorize();               // makes a waiting authorize() return early
    // Access token with at least `minRemainingSec` of life left, refreshing it if needed.
    bool freshToken(std::wstring& token, std::wstring& error, int minRemainingSec = 120);
    void disconnect();                    // forgets the login and deletes gdrive.dat

    // ---- Drive API ----------------------------------------------------------------------------
    // Folders and audio files directly inside `folderId` (an id, kMyDrive or kSharedWithMe),
    // folders first, then by name.
    bool listFolder(const std::wstring& folderId, const std::wstring& pageToken, Listing& out, std::wstring& error);
    // Audio files whose name contains `text`, anywhere in the user's Drive.
    bool searchAudio(const std::wstring& text, const std::wstring& pageToken, Listing& out, std::wstring& error);
    bool getFile(const std::wstring& fileId, File& out, std::wstring& error);

    // ---- cache --------------------------------------------------------------------------------
    // Downloads the file into this session's cache folder (once; later calls return the same path)
    // and returns its local path. `cancel` (optional) aborts the download when set.
    bool download(const std::wstring& fileId, std::wstring& localPath, std::wstring& error,
                  const std::atomic<bool>* cancel = nullptr);
    // Local path of a file that is already downloaded, without blocking. False if it is not (yet).
    bool cachedPath(const std::wstring& fileId, std::wstring& localPath) const;
    // Deletes one cached file the player is done with. A file that is still open (the player may hold the
    // previous song for a moment) is retried on later calls, and at the latest goes with shutdown().
    void release(const std::wstring& localPath);
    void clearCache();                            // deletes every file this session downloaded
    // Stops downloads, deletes this session's cache folder. Call after playback has stopped (a file
    // that is still open cannot be deleted; the next start deletes it then).
    void shutdown();
    std::wstring sessionCacheDir() const;  // empty until the first download
    static std::wstring defaultCacheRoot();  // %LOCALAPPDATA%\wnamp\drive-cache (not created)

    // ---- helpers (no network; public for the unit tests) ----------------------------------------
    // Playlist entries for Drive files are "gdrive:<fileId>".
    static bool isDriveUri(const std::wstring& text);
    static std::wstring makeUri(const std::wstring& fileId);
    static std::wstring fileIdFromUri(const std::wstring& uri);  // empty if not a gdrive: URI
    // Audio by MIME type (audio/*) or, for files Drive did not recognise, by extension.
    static bool isAudio(const std::wstring& name, const std::wstring& mimeType);
    // Escapes ' and \ for a Drive query string literal.
    static std::wstring escapeQueryLiteral(const std::wstring& text);
    // Parses a files.list response; keeps folders and audio files only. False if it is not valid JSON.
    static bool parseListing(const std::string& json, Listing& out);
    // Deletes every session folder under `cacheRoot` whose player is gone (its lock file is not held).
    // Returns how many folders were deleted.
    static int cleanupStaleCaches(const std::wstring& cacheRoot);

private:
    bool exchangeToken(const std::string& form, std::wstring& error, bool& revoked);
    bool storeLogin() const;
    void fetchAccountName();
    bool apiGet(const std::wstring& pathAndQuery, std::string& body, std::wstring& error);
    bool ensureSessionDir(std::wstring& error);
    void retryPendingDeletes();
    bool listQuery(const std::wstring& query, const std::wstring& orderBy, const std::wstring& pageToken,
                   Listing& out, std::wstring& error);

    const std::wstring storePath_;
    const std::wstring cacheRoot_;

    mutable std::mutex mutex_;
    std::wstring clientId_;
    std::wstring clientSecret_;
    std::string refreshToken_;
    std::string accessToken_;
    ULONGLONG accessExpiresTick_ = 0;
    std::wstring accountName_;
    std::atomic<bool> cancelAuth_{false};
    std::atomic<bool> authorizing_{false};
    std::atomic<bool> shuttingDown_{false};

    // Cache state (guarded by cacheMutex_).
    mutable std::mutex cacheMutex_;
    std::wstring sessionDir_;
    HANDLE lockFile_ = INVALID_HANDLE_VALUE;
    std::map<std::wstring, std::wstring> cachedById_;  // file id -> local path of a finished download
    std::set<std::wstring> downloading_;               // file ids being downloaded right now
    std::vector<std::wstring> pendingDelete_;          // released but still open: retried on later calls
};

}  // namespace gdrive
