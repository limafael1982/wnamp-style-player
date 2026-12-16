// Dependency-free unit tests for gdrive::GoogleDrive: everything that works without the network
// (URIs, file type detection, query escaping, listing parsing) and the download cache's cleanup rules.
// Exit code 0 = all passed.
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "gdrive/GoogleDrive.h"

namespace fs = std::filesystem;
using gdrive::GoogleDrive;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) {                                                                 \
            ++g_failures;                                                              \
            std::cout << "    FAIL " << __FILE__ << ":" << __LINE__ << ": " #cond "\n"; \
        }                                                                              \
    } while (0)

fs::path makeTempRoot(const wchar_t* name) {
    const fs::path root = fs::temp_directory_path() / L"wnamp-gdrive-tests" / name;
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);
    return root;
}

void writeFile(const fs::path& path, const char* text) {
    std::ofstream(path, std::ios::binary) << text;
}

// Holds a lock file the way a running player does (open, no delete sharing, deleted on close).
HANDLE holdLock(const fs::path& dir) {
    return CreateFileW((dir / L".lock").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
}

// ---- URIs ---------------------------------------------------------------------------------------

void test_uris() {
    CHECK(GoogleDrive::makeUri(L"1AbC_d-9") == L"gdrive:1AbC_d-9");
    CHECK(GoogleDrive::isDriveUri(L"gdrive:1AbC"));
    CHECK(!GoogleDrive::isDriveUri(L"gdrive:"));
    CHECK(!GoogleDrive::isDriveUri(L"spotify:track:x"));
    CHECK(!GoogleDrive::isDriveUri(L"C:\\gdrive:x.mp3"));
    CHECK(GoogleDrive::fileIdFromUri(L"gdrive:1AbC") == L"1AbC");
    CHECK(GoogleDrive::fileIdFromUri(L"C:\\a.mp3").empty());
    CHECK(GoogleDrive::fileIdFromUri(GoogleDrive::makeUri(L"xyz")) == L"xyz");
}

// ---- file types -----------------------------------------------------------------------------------

void test_isAudio() {
    CHECK(GoogleDrive::isAudio(L"a.mp3", L"audio/mpeg"));
    CHECK(GoogleDrive::isAudio(L"no extension", L"audio/flac"));
    CHECK(GoogleDrive::isAudio(L"a.ogg", L"application/ogg"));
    // Drive often labels these application/octet-stream: the extension decides.
    CHECK(GoogleDrive::isAudio(L"Song.FLAC", L"application/octet-stream"));
    CHECK(GoogleDrive::isAudio(L"x.opus", L"application/octet-stream"));
    CHECK(GoogleDrive::isAudio(L"x.m4a", L""));
    CHECK(!GoogleDrive::isAudio(L"notes.txt", L"text/plain"));
    CHECK(!GoogleDrive::isAudio(L"video.mp4", L"video/mp4"));
    CHECK(!GoogleDrive::isAudio(L"cover.jpg", L"image/jpeg"));
    CHECK(!GoogleDrive::isAudio(L"Doc", L"application/vnd.google-apps.document"));
    CHECK(!GoogleDrive::isAudio(L"fake.mp3", L"application/vnd.google-apps.shortcut"));
    CHECK(!GoogleDrive::isAudio(L"archive.zip", L"application/zip"));
    CHECK(!GoogleDrive::isAudio(L"mp3", L"application/octet-stream"));
}

// ---- queries ---------------------------------------------------------------------------------------

void test_escapeQueryLiteral() {
    CHECK(GoogleDrive::escapeQueryLiteral(L"plain") == L"plain");
    CHECK(GoogleDrive::escapeQueryLiteral(L"Don't") == L"Don\\'t");
    CHECK(GoogleDrive::escapeQueryLiteral(L"a\\b") == L"a\\\\b");
    CHECK(GoogleDrive::escapeQueryLiteral(L"' or '1'='1") == L"\\' or \\'1\\'=\\'1");
}

// ---- listing JSON -------------------------------------------------------------------------------------

void test_parseListing_keeps_folders_and_audio() {
    const std::string json = R"({
      "nextPageToken": "tok123",
      "files": [
        {"id": "f1", "name": "Albums", "mimeType": "application/vnd.google-apps.folder"},
        {"id": "a1", "name": "Song.mp3", "mimeType": "audio/mpeg", "size": "4194304"},
        {"id": "a2", "name": "Live.flac", "mimeType": "application/octet-stream", "size": 1000},
        {"id": "d1", "name": "Notes", "mimeType": "application/vnd.google-apps.document"},
        {"id": "p1", "name": "cover.jpg", "mimeType": "image/jpeg", "size": "12"}
      ]
    })";
    gdrive::Listing out;
    CHECK(GoogleDrive::parseListing(json, out));
    CHECK(out.nextPageToken == L"tok123");
    CHECK(out.files.size() == 3);
    if (out.files.size() != 3) return;
    CHECK(out.files[0].id == L"f1" && out.files[0].folder && out.files[0].size == -1);
    CHECK(out.files[1].name == L"Song.mp3" && !out.files[1].folder && out.files[1].size == 4194304);
    CHECK(out.files[2].id == L"a2" && out.files[2].size == 1000);
}

void test_parseListing_unicode_and_escapes() {
    const std::string json =
        R"({"files":[{"id":"u1","name":"Caf\u00e9 \"Live\" \ud83c\udfb5.mp3","mimeType":"audio/mpeg"},)"
        R"({"id":"u2","name":"Beyonc)" "\xC3\xA9" R"(.mp3","mimeType":"audio/mpeg"}]})";
    gdrive::Listing out;
    CHECK(GoogleDrive::parseListing(json, out));
    CHECK(out.nextPageToken.empty());
    CHECK(out.files.size() == 2);
    if (out.files.size() != 2) return;
    CHECK(out.files[0].name == L"Caf\u00e9 \"Live\" \U0001F3B5.mp3");
    CHECK(out.files[1].name == L"Beyonc\u00e9.mp3");
}

void test_parseListing_edge_cases() {
    gdrive::Listing out;
    CHECK(GoogleDrive::parseListing("{}", out));
    CHECK(out.files.empty());
    CHECK(GoogleDrive::parseListing(R"({"files":[]})", out));
    CHECK(!GoogleDrive::parseListing("", out));
    CHECK(!GoogleDrive::parseListing("not json", out));
    CHECK(!GoogleDrive::parseListing(R"({"files":[{"id":"x")", out));  // truncated
    CHECK(!GoogleDrive::parseListing(R"({"files":"nope"})", out));
    CHECK(!GoogleDrive::parseListing("[]", out));
    // An entry without an id is skipped, not fatal.
    CHECK(GoogleDrive::parseListing(R"({"files":[{"name":"a.mp3","mimeType":"audio/mpeg"}]})", out));
    CHECK(out.files.empty());
}

// ---- cache cleanup ---------------------------------------------------------------------------------------

void test_cleanup_removes_only_dead_sessions() {
    const fs::path root = makeTempRoot(L"cleanup");
    const fs::path dead = root / L"1234-5678";          // crashed player: no lock file
    const fs::path deadWithLock = root / L"99-1";       // lock file left behind but nobody holds it
    const fs::path alive = root / L"4321-8765";         // a running player holds its lock
    const fs::path notOurs = root / L"keep-me-please";  // anything else is never touched
    const fs::path notOurs2 = root / L"12345";
    for (const auto& d : {dead, deadWithLock, alive, notOurs, notOurs2}) fs::create_directories(d);
    writeFile(dead / L"song.mp3", "x");
    writeFile(dead / L"half.flac.part", "x");
    writeFile(deadWithLock / L".lock", "");
    writeFile(deadWithLock / L"song.mp3", "x");
    writeFile(alive / L"song.mp3", "x");
    writeFile(notOurs / L"file.txt", "x");
    writeFile(notOurs2 / L"file.txt", "x");
    HANDLE lock = holdLock(alive);
    CHECK(lock != INVALID_HANDLE_VALUE);

    CHECK(GoogleDrive::cleanupStaleCaches(root.wstring()) == 2);
    CHECK(!fs::exists(dead));
    CHECK(!fs::exists(deadWithLock));
    CHECK(fs::exists(alive / L"song.mp3"));
    CHECK(fs::exists(notOurs / L"file.txt"));
    CHECK(fs::exists(notOurs2 / L"file.txt"));

    CloseHandle(lock);  // the "running" player exits without cleaning up
    CHECK(GoogleDrive::cleanupStaleCaches(root.wstring()) == 1);
    CHECK(!fs::exists(alive));
    CHECK(fs::exists(notOurs));
}

void test_cleanup_tolerates_missing_root() {
    CHECK(GoogleDrive::cleanupStaleCaches(L"") == 0);
    CHECK(GoogleDrive::cleanupStaleCaches((fs::temp_directory_path() / L"wnamp-no-such-dir-xyz").wstring()) == 0);
}

void test_session_lifecycle() {
    const fs::path root = makeTempRoot(L"session");
    const fs::path config = makeTempRoot(L"session-config");
    const fs::path leftover = root / L"777-777";
    fs::create_directories(leftover);
    writeFile(leftover / L"old.mp3", "x");

    GoogleDrive drive(config.wstring(), root.wstring());
    CHECK(!fs::exists(leftover));  // a previous run's songs are gone as soon as the player starts
    CHECK(drive.sessionCacheDir().empty());  // nothing is created until something is downloaded

    // Not connected: the download fails, but only after its session folder was set up.
    std::wstring path, error;
    CHECK(!drive.download(L"someFileId", path, error));
    CHECK(!error.empty());
    const std::wstring session = drive.sessionCacheDir();
    CHECK(!session.empty());
    CHECK(fs::exists(session));
    writeFile(fs::path(session) / L"someFileId.mp3", "song");

    // Another player starting now must leave this running player's folder alone.
    CHECK(GoogleDrive::cleanupStaleCaches(root.wstring()) == 0);
    CHECK(fs::exists(fs::path(session) / L"someFileId.mp3"));

    // release() only ever deletes inside the session folder.
    const fs::path outside = root / L"outside.mp3";
    writeFile(outside, "x");
    drive.release(outside.wstring());
    CHECK(fs::exists(outside));
    drive.release((fs::path(session) / L"someFileId.mp3").wstring());
    CHECK(!fs::exists(fs::path(session) / L"someFileId.mp3"));

    // Closing the player deletes the whole session folder.
    writeFile(fs::path(session) / L"another.flac", "song");
    drive.shutdown();
    CHECK(!fs::exists(session));
    CHECK(drive.sessionCacheDir().empty());
    CHECK(fs::exists(outside));
    CHECK(!drive.download(L"someFileId", path, error));  // no new downloads once closing
    CHECK(drive.sessionCacheDir().empty());
}

void test_release_retries_a_file_still_open() {
    const fs::path root = makeTempRoot(L"pending");
    GoogleDrive drive(makeTempRoot(L"pending-config").wstring(), root.wstring());
    std::wstring path, error;
    drive.download(L"x", path, error);  // offline: only sets up the session folder
    const fs::path session = drive.sessionCacheDir();
    CHECK(!session.empty());
    const fs::path song = session / L"x.mp3";
    writeFile(song, "song");
    CHECK(!drive.cachedPath(L"x", path));  // only finished downloads count as cached

    // The player still has the previous song open (no delete sharing, like a decoder would).
    HANDLE open = CreateFileW(song.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(open != INVALID_HANDLE_VALUE);
    drive.release(song.wstring());
    CHECK(fs::exists(song));
    CloseHandle(open);
    drive.release((session / L"another.mp3").wstring());  // any later call retries it
    CHECK(!fs::exists(song));
    drive.shutdown();
    CHECK(!fs::exists(session));
}

void test_destructor_clears_cache() {
    const fs::path root = makeTempRoot(L"dtor");
    std::wstring session;
    {
        GoogleDrive drive(makeTempRoot(L"dtor-config").wstring(), root.wstring());
        std::wstring path, error;
        drive.download(L"abc", path, error);
        session = drive.sessionCacheDir();
        CHECK(!session.empty());
        writeFile(fs::path(session) / L"abc.mp3", "song");
    }
    CHECK(!session.empty() && !fs::exists(session));
}

void test_download_rejects_bad_ids() {
    GoogleDrive drive(makeTempRoot(L"badid-config").wstring(), makeTempRoot(L"badid").wstring());
    std::wstring path, error;
    for (const wchar_t* bad : {L"", L"..\\evil", L"a/b", L"c:x", L"x*y"}) {
        error.clear();
        CHECK(!drive.download(bad, path, error));
        CHECK(!error.empty());
    }
    CHECK(drive.sessionCacheDir().empty());
}

// ---- login state (offline) ------------------------------------------------------------------------------

void test_login_state_offline() {
    const fs::path config = makeTempRoot(L"login-config");
    GoogleDrive drive(config.wstring(), makeTempRoot(L"login-cache").wstring());
    CHECK(!drive.hasClient());
    CHECK(!drive.connected());
    CHECK(!drive.loadStored());  // no gdrive.dat yet
    drive.setClient(L"id.apps.googleusercontent.com", L"");
    CHECK(!drive.hasClient());  // a desktop client needs its secret too
    drive.setClient(L"id.apps.googleusercontent.com", L"secret");
    CHECK(drive.hasClient());
    std::wstring token, error;
    CHECK(!drive.freshToken(token, error));
    CHECK(!error.empty());

    // A corrupt gdrive.dat is ignored, not trusted.
    writeFile(config / L"gdrive.dat", "garbage");
    CHECK(!drive.loadStored());
    CHECK(!drive.connected());

    // Changing the Client ID forgets the stored login file.
    drive.setClient(L"other.apps.googleusercontent.com", L"secret");
    CHECK(!fs::exists(config / L"gdrive.dat"));
}

}  // namespace

int main() {
    struct Test {
        const char* name;
        void (*fn)();
    } tests[] = {
        {"test_uris", test_uris},
        {"test_isAudio", test_isAudio},
        {"test_escapeQueryLiteral", test_escapeQueryLiteral},
        {"test_parseListing_keeps_folders_and_audio", test_parseListing_keeps_folders_and_audio},
        {"test_parseListing_unicode_and_escapes", test_parseListing_unicode_and_escapes},
        {"test_parseListing_edge_cases", test_parseListing_edge_cases},
        {"test_cleanup_removes_only_dead_sessions", test_cleanup_removes_only_dead_sessions},
        {"test_cleanup_tolerates_missing_root", test_cleanup_tolerates_missing_root},
        {"test_session_lifecycle", test_session_lifecycle},
        {"test_release_retries_a_file_still_open", test_release_retries_a_file_still_open},
        {"test_destructor_clears_cache", test_destructor_clears_cache},
        {"test_download_rejects_bad_ids", test_download_rejects_bad_ids},
        {"test_login_state_offline", test_login_state_offline},
    };
    int failedTests = 0;
    for (const Test& t : tests) {
        const int before = g_failures;
        t.fn();
        const bool ok = g_failures == before;
        if (!ok) ++failedTests;
        std::cout << (ok ? "  [ OK ] " : "  [FAIL] ") << t.name << "\n";
    }
    std::error_code ec;
    fs::remove_all(fs::temp_directory_path() / L"wnamp-gdrive-tests", ec);
    const int total = static_cast<int>(sizeof(tests) / sizeof(tests[0]));
    std::cout << (total - failedTests) << "/" << total << " tests passed (" << g_checks << " checks)\n";
    return g_failures == 0 ? 0 : 1;
}
