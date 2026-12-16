// Dependency-free unit tests for playlist/PlaylistIo (m3u, pls, xspf). Exit code 0 = all passed.
#include <windows.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "playlist/Playlist.h"
#include "playlist/PlaylistIo.h"

namespace fs = std::filesystem;

namespace {

std::wstring g_dataDir = L"tests/data";  // overridden by argv[1] (CMake passes the real folder)
int g_failures = 0;
int g_checks = 0;
std::string g_current;

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

void fail(const char* file, int line, const std::string& msg) {
    ++g_failures;
    std::cout << "    FAIL " << file << ":" << line << " (" << g_current << "): " << msg << "\n";
}

#define CHECK(cond)                                         \
    do {                                                    \
        ++g_checks;                                         \
        if (!(cond)) fail(__FILE__, __LINE__, #cond);       \
    } while (0)

#define CHECK_WEQ(actual, expected)                                                                        \
    do {                                                                                                   \
        ++g_checks;                                                                                        \
        const std::wstring a_ = (actual), e_ = (expected);                                                 \
        if (a_ != e_) fail(__FILE__, __LINE__, #actual " == " #expected "\n      actual:   " + narrow(a_) + \
                                                   "\n      expected: " + narrow(e_));                     \
    } while (0)

#define CHECK_NEAR(actual, expected)                                                                \
    do {                                                                                            \
        ++g_checks;                                                                                 \
        if (std::fabs((double)(actual) - (double)(expected)) > 1e-6)                                \
            fail(__FILE__, __LINE__, #actual " ~= " #expected);                                     \
    } while (0)

// ---- helpers ------------------------------------------------------------------------------

fs::path tempDir() {
    static const fs::path dir = [] {
        fs::path p = fs::temp_directory_path() / L"wnamp_tests";
        std::error_code ec;
        fs::remove_all(p, ec);
        fs::create_directories(p, ec);
        return p;
    }();
    return dir;
}

// Writes raw bytes (tests control the encoding) and returns the file's path.
std::wstring writeTemp(const std::wstring& name, const std::string& bytes) {
    const fs::path p = tempDir() / name;
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(bytes.data(), (std::streamsize)bytes.size());
    return p.wstring();
}

std::string xspf(const std::string& tracks) {
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<playlist version=\"1\" xmlns=\"http://xspf.org/ns/0/\"><trackList>" +
           tracks + "</trackList></playlist>";
}

std::string trackWithLocation(const std::string& location) {
    return "<track><location>" + location + "</location></track>";
}

std::vector<PlaylistEntry> loadEntries(const std::wstring& path) {
    std::vector<PlaylistEntry> out;
    CHECK(loadPlaylistEntries(path, out));
    return out;
}

// Loads a one-track xspf and returns the resolved path.
std::wstring resolveSingle(const std::string& location) {
    const auto entries = loadEntries(writeTemp(L"single.xspf", xspf(trackWithLocation(location))));
    CHECK(entries.size() == 1);
    return entries.empty() ? std::wstring() : entries[0].path;
}

// ---- xspf ---------------------------------------------------------------------------------

void test_xspf_percent_encoded_path_without_scheme() {
    // The form written by the Spotify-download exporter: "C%3A/..." with no file:// prefix.
    CHECK_WEQ(resolveSingle("C%3A/Users/Cloud/Music/So Real %28Original Mix%29.flac"),
              L"C:\\Users\\Cloud\\Music\\So Real (Original Mix).flac");
}

void test_xspf_file_uri() {
    CHECK_WEQ(resolveSingle("file:///C:/Music/a%20b.mp3"), L"C:\\Music\\a b.mp3");
    CHECK_WEQ(resolveSingle("FILE:///C:/Music/x.mp3"), L"C:\\Music\\x.mp3");
    CHECK_WEQ(resolveSingle("file://localhost/C:/Music/x.mp3"), L"C:\\Music\\x.mp3");
}

void test_xspf_utf8_percent_escapes() {
    // %C3%A9 = e-acute, %E2%82%AC = euro sign
    CHECK_WEQ(resolveSingle("C%3A/Music/Caf%C3%A9 %E2%82%AC.mp3"), L"C:\\Music\\Caf\u00e9 \u20ac.mp3");
}

void test_xspf_raw_utf8_in_location() {
    CHECK_WEQ(resolveSingle("C:/Music/Caf\xC3\xA9.mp3"), L"C:\\Music\\Caf\u00e9.mp3");
}

void test_xspf_relative_path_resolved_against_playlist_folder() {
    const std::wstring playlist = writeTemp(L"rel.xspf", xspf(trackWithLocation("music/a%20b.mp3")));
    const auto entries = loadEntries(playlist);
    CHECK(entries.size() == 1);
    if (entries.empty()) return;
    const fs::path expected = (fs::path(playlist).parent_path() / L"music" / L"a b.mp3").lexically_normal();
    CHECK_WEQ(entries[0].path, expected.wstring());
}

void test_xspf_spotify_uri() {
    CHECK_WEQ(resolveSingle("spotify%3Atrack%3A0lnKVyIOkwBarrfX1IlMDY"), L"spotify:track:0lnKVyIOkwBarrfX1IlMDY");
    CHECK_WEQ(resolveSingle("spotify:track:6Ojkrdn796jJbqvGCuvUAw"), L"spotify:track:6Ojkrdn796jJbqvGCuvUAw");
}

void test_xspf_stream_url_untouched() {
    CHECK_WEQ(resolveSingle("http://example.com/a%20b/stream?x=1&amp;y=2"), L"http://example.com/a%20b/stream?x=1&y=2");
    CHECK_WEQ(resolveSingle("https://example.com/live.mp3"), L"https://example.com/live.mp3");
}

void test_xspf_xml_entities() {
    const auto entries = loadEntries(writeTemp(
        L"ent.xspf", xspf("<track><location>C:/M/Rock &amp; Roll.mp3</location>"
                          "<title>AC/DC &lt;Live&gt; &quot;x&quot; &#233; &#x20AC;</title></track>")));
    CHECK(entries.size() == 1);
    if (entries.empty()) return;
    CHECK_WEQ(entries[0].path, L"C:\\M\\Rock & Roll.mp3");
    CHECK_WEQ(entries[0].tagTitle, L"AC/DC <Live> \"x\" \u00e9 \u20ac");
}

// Local files keep the playlist's metadata in tagTitle/artist/album and leave `title` empty, so
// their own tags are read; streams and Spotify tracks have no tags, so they get "Artist - Title".
void test_xspf_metadata() {
    const auto entries = loadEntries(writeTemp(
        L"meta.xspf", xspf("<track><location>C:/a.mp3</location><title>So Real</title>"
                          "<creator>Silent Gloves</creator><album>EP</album><duration>284797</duration>"
                          "<trackNum>1</trackNum></track>")));
    CHECK(entries.size() == 1);
    if (entries.empty()) return;
    CHECK(entries[0].title.empty());
    CHECK_WEQ(entries[0].tagTitle, L"So Real");
    CHECK_WEQ(entries[0].artist, L"Silent Gloves");
    CHECK_WEQ(entries[0].album, L"EP");
    CHECK(entries[0].trackNum == 1);
    CHECK_NEAR(entries[0].durationSec, 284.797);
}

void test_xspf_stream_gets_artist_title() {
    const auto entries = loadEntries(writeTemp(
        L"meta2.xspf", xspf("<track><location>http://x.example/s.mp3</location><title>Song</title>"
                           "<creator>Band</creator></track>"
                           "<track><location>http://x.example/t.mp3</location><title>Only Title</title></track>")));
    CHECK(entries.size() == 2);
    if (entries.size() < 2) return;
    CHECK_WEQ(entries[0].title, L"Band - Song");
    CHECK_WEQ(entries[1].title, L"Only Title");
}

void test_xspf_title_without_creator() {
    const auto entries = loadEntries(
        writeTemp(L"t.xspf", xspf("<track><location>C:/a.mp3</location><title>Only Title</title></track>")));
    CHECK(entries.size() == 1);
    if (entries.empty()) return;
    CHECK_WEQ(entries[0].tagTitle, L"Only Title");
    CHECK(entries[0].artist.empty());
}

void test_xspf_missing_metadata_gives_defaults() {
    const auto entries = loadEntries(writeTemp(L"nometa.xspf", xspf(trackWithLocation("C:/a.mp3"))));
    CHECK(entries.size() == 1);
    if (entries.empty()) return;
    CHECK(entries[0].title.empty());
    CHECK(entries[0].durationSec < 0);
}

void test_xspf_bad_duration_is_ignored() {
    for (const char* bad : {"abc", "", "-5", "0"}) {
        const auto entries = loadEntries(writeTemp(
            L"dur.xspf", xspf(std::string("<track><location>C:/a.mp3</location><duration>") + bad +
                              "</duration></track>")));
        CHECK(entries.size() == 1);
        if (!entries.empty()) CHECK(entries[0].durationSec < 0);
    }
}

void test_xspf_fields_do_not_leak_between_tracks() {
    const auto entries = loadEntries(writeTemp(
        L"leak.xspf", xspf("<track><location>C:/a.mp3</location><title>A</title><duration>1000</duration></track>"
                          "<track><location>C:/b.mp3</location></track>")));
    CHECK(entries.size() == 2);
    if (entries.size() < 2) return;
    CHECK_WEQ(entries[0].tagTitle, L"A");
    CHECK(entries[1].tagTitle.empty());
    CHECK(entries[1].durationSec < 0);
}

void test_xspf_track_without_location_is_skipped() {
    const auto entries = loadEntries(writeTemp(
        L"noloc.xspf", xspf("<track><title>No location</title></track>" + trackWithLocation("C:/ok.mp3"))));
    CHECK(entries.size() == 1);
    if (!entries.empty()) CHECK_WEQ(entries[0].path, L"C:\\ok.mp3");
}

void test_xspf_empty_location_is_skipped() {
    const auto entries = loadEntries(writeTemp(L"emptyloc.xspf", xspf(trackWithLocation("  "))));
    CHECK(entries.empty());
}

void test_xspf_tracklist_element_is_not_a_track() {
    // "<trackList" starts with "<track"; it must not be parsed as a track.
    const auto entries = loadEntries(writeTemp(L"tl.xspf", xspf(trackWithLocation("C:/a.mp3"))));
    CHECK(entries.size() == 1);
}

void test_xspf_track_with_attributes_and_mixed_case() {
    const auto entries = loadEntries(writeTemp(
        L"attr.xspf", "<playlist><trackList>\n<TRACK id=\"1\">\n<Location>C:/a.mp3</Location>\n</TRACK>\n"
                      "</trackList></playlist>"));
    // Tag names are matched case-insensitively.
    CHECK(entries.size() == 1);
}

void test_xspf_order_is_preserved() {
    const auto entries = loadEntries(writeTemp(
        L"order.xspf", xspf(trackWithLocation("C:/3.mp3") + trackWithLocation("C:/1.mp3") +
                            trackWithLocation("C:/2.mp3"))));
    CHECK(entries.size() == 3);
    if (entries.size() < 3) return;
    CHECK_WEQ(entries[0].path, L"C:\\3.mp3");
    CHECK_WEQ(entries[1].path, L"C:\\1.mp3");
    CHECK_WEQ(entries[2].path, L"C:\\2.mp3");
}

void test_xspf_utf8_bom_is_skipped() {
    const auto entries = loadEntries(writeTemp(L"bom.xspf", "\xEF\xBB\xBF" + xspf(trackWithLocation("C:/a.mp3"))));
    CHECK(entries.size() == 1);
}

void test_xspf_malformed_does_not_crash() {
    for (const char* text : {"", "<playlist>", "<track>", "<track><location>", "<track><location>C:/a.mp3",
                             "<track><location>C:/a.mp3</location>", "<track></track><track>", "&&&&;;;%%%",
                             "<track><location>%</location></track>", "<track><location>%2</location></track>",
                             "<track><location>&#99999999999;</location></track>"}) {
        std::vector<PlaylistEntry> out;
        CHECK(loadPlaylistEntries(writeTemp(L"bad.xspf", text), out));  // must return, not throw
    }
}

void test_xspf_fixture_file() {
    const auto entries = loadEntries(g_dataDir + L"/sample.xspf");
    CHECK(entries.size() == 3);
    if (entries.size() < 3) return;
    CHECK_WEQ(entries[0].path, L"C:\\Music\\Artist\\Album\\01 - So Real (Original Mix).flac");
    CHECK_WEQ(entries[0].tagTitle, L"So Real");
    CHECK_WEQ(entries[0].artist, L"Artist feat. Someone");
    CHECK_NEAR(entries[0].durationSec, 284.797);
    CHECK_WEQ(entries[1].path, L"spotify:track:0lnKVyIOkwBarrfX1IlMDY");
    CHECK_WEQ(entries[1].title, L"Warm Digits, The Orielles - Shake The Wheels Off (feat. The Orielles)");
    CHECK_WEQ(entries[1].imageUrl, L"https://i.scdn.co/image/ab67616d0000b273671058ed247cf9653f404f23");
    CHECK_NEAR(entries[1].durationSec, 245.2);
    CHECK_WEQ(entries[2].path, L"C:\\Music\\Tamaryn\\Terrified.mp3");
    CHECK_WEQ(entries[2].tagTitle, L"Terrified");
    CHECK(entries[2].durationSec < 0);
}

void test_xspf_loadPlaylistFile_returns_paths_only() {
    std::vector<std::wstring> paths;
    CHECK(loadPlaylistFile(g_dataDir + L"/sample.xspf", paths));
    CHECK(paths.size() == 3);
    if (paths.size() == 3) CHECK_WEQ(paths[1], L"spotify:track:0lnKVyIOkwBarrfX1IlMDY");
}

void test_extension_is_case_insensitive() {
    const std::wstring p = writeTemp(L"UPPER.XSPF", xspf(trackWithLocation("C:/a.mp3")));
    CHECK(loadEntries(p).size() == 1);
}

// ---- m3u / pls (regression) ---------------------------------------------------------------

void test_m3u_basic() {
    const std::wstring p = writeTemp(L"a.m3u", "#EXTM3U\r\n#EXTINF:10,Title\r\nC:\\a.mp3\r\n\r\nC:\\b.mp3\r\n");
    std::vector<std::wstring> paths;
    CHECK(loadPlaylistFile(p, paths));
    CHECK(paths.size() == 2);
    if (paths.size() == 2) {
        CHECK_WEQ(paths[0], L"C:\\a.mp3");
        CHECK_WEQ(paths[1], L"C:\\b.mp3");
    }
}

void test_m3u_extinf() {
    // #EXTINF duration is kept; the title only for streams/Spotify (local files read their tags).
    const auto entries =
        loadEntries(writeTemp(L"b.m3u8", "#EXTM3U\n#EXTINF:10,Title\nC:\\a.mp3\n#EXTINF:-1,Radio\nhttp://x.example/s\n"));
    CHECK(entries.size() == 2);
    if (entries.size() < 2) return;
    CHECK(entries[0].title.empty());
    CHECK_NEAR(entries[0].durationSec, 10.0);
    CHECK_WEQ(entries[1].title, L"Radio");
    CHECK(entries[1].durationSec < 0);
}

void test_m3u_spotify_and_url() {
    const std::wstring p = writeTemp(L"c.m3u8", "spotify:track:abc\nhttp://x.example/s.mp3\n");
    std::vector<std::wstring> paths;
    CHECK(loadPlaylistFile(p, paths));
    CHECK(paths.size() == 2);
    if (paths.size() == 2) {
        CHECK_WEQ(paths[0], L"spotify:track:abc");
        CHECK_WEQ(paths[1], L"http://x.example/s.mp3");
    }
}

// Google Drive songs are "gdrive:<file id>": a link, never a path, and their titles come from the playlist.
void test_gdrive_entries_survive_every_format() {
    Playlist pl;
    pl.add(L"gdrive:1AbC_d-9xyz", L"01 - Intro");
    pl.add(L"C:\\local.mp3", L"Local");
    CHECK(!pl.at(0).needsTags);  // nothing to read until it is downloaded
    pl.setDuration(0, 61.0);
    for (const wchar_t* name : {L"drive.m3u8", L"drive.pls", L"drive.xspf"}) {
        const std::wstring out = (tempDir() / L"sub" / name).wstring();
        fs::create_directories(tempDir() / L"sub");
        CHECK(savePlaylistFile(out, pl));
        const auto entries = loadEntries(out);
        CHECK(entries.size() == 2);
        if (entries.size() != 2) continue;
        CHECK_WEQ(entries[0].path, L"gdrive:1AbC_d-9xyz");  // not resolved against the playlist's folder
        CHECK_WEQ(entries[0].title, L"01 - Intro");
        CHECK_NEAR(entries[0].durationSec, 61.0);
    }
    const auto plain = loadEntries(writeTemp(L"g.m3u", "gdrive:abc\n"));
    CHECK(plain.size() == 1);
    if (!plain.empty()) CHECK_WEQ(plain[0].path, L"gdrive:abc");
}

void test_pls_basic_and_order() {
    const std::wstring p = writeTemp(L"a.pls", "[playlist]\nFile2=C:\\two.mp3\nFile1=C:\\one.mp3\nTitle1=One\nNumberOfEntries=2\n");
    std::vector<std::wstring> paths;
    CHECK(loadPlaylistFile(p, paths));
    CHECK(paths.size() == 2);
    if (paths.size() == 2) {
        CHECK_WEQ(paths[0], L"C:\\one.mp3");
        CHECK_WEQ(paths[1], L"C:\\two.mp3");
    }
}

void test_missing_file_returns_false() {
    std::vector<std::wstring> paths;
    CHECK(!loadPlaylistFile((tempDir() / L"does_not_exist.xspf").wstring(), paths));
    std::vector<PlaylistEntry> entries;
    CHECK(!loadPlaylistEntries((tempDir() / L"does_not_exist.m3u").wstring(), entries));
}

void test_save_then_load_roundtrip_m3u8() {
    Playlist pl;
    pl.add(L"C:\\Music\\a.mp3", L"A");
    pl.add(L"spotify:track:xyz", L"Artist - Song");
    pl.setDuration(1, 12.4);
    const std::wstring p = (tempDir() / L"roundtrip.m3u8").wstring();
    CHECK(savePlaylistFile(p, pl));
    std::vector<std::wstring> paths;
    CHECK(loadPlaylistFile(p, paths));
    CHECK(paths.size() == 2);
    if (paths.size() == 2) {
        CHECK_WEQ(paths[0], L"C:\\Music\\a.mp3");
        CHECK_WEQ(paths[1], L"spotify:track:xyz");
    }
}


// ---- addPathsExpandingPlaylists / isPlaylistFile ---------------------------------------------

void test_isPlaylistFile() {
    CHECK(isPlaylistFile(L"C:\\x\\a.xspf"));
    CHECK(isPlaylistFile(L"a.XSPF"));
    CHECK(isPlaylistFile(L"a.m3u"));
    CHECK(isPlaylistFile(L"a.m3u8"));
    CHECK(isPlaylistFile(L"a.pls"));
    CHECK(!isPlaylistFile(L"a.mp3"));
    CHECK(!isPlaylistFile(L"a.xspf.mp3"));
    CHECK(!isPlaylistFile(L"xspf"));
    CHECK(!isPlaylistFile(L""));
}

void test_add_expands_xspf_with_metadata() {
    Playlist pl;
    const size_t added = addPathsExpandingPlaylists(pl, {g_dataDir + L"/sample.xspf"});
    CHECK(added == 3);
    CHECK(pl.size() == 3);
    if (pl.size() < 3) return;
    CHECK_WEQ(pl.at(0).tagTitle, L"So Real");  // shown once the tag reader fills `title`
    CHECK_WEQ(pl.at(0).artist, L"Artist feat. Someone");
    CHECK_NEAR(pl.at(0).durationSec, 284.797);
    CHECK_WEQ(pl.at(1).path, L"spotify:track:0lnKVyIOkwBarrfX1IlMDY");
    CHECK_WEQ(pl.at(1).title, L"Warm Digits, The Orielles - Shake The Wheels Off (feat. The Orielles)");
    CHECK(pl.at(2).durationSec < 0);
}

void test_add_mixes_plain_files_and_playlists_in_order() {
    const std::wstring list = writeTemp(L"mix.xspf", xspf(trackWithLocation("C:/b.mp3") + trackWithLocation("C:/c.mp3")));
    Playlist pl;
    pl.add(L"C:\\existing.mp3");
    const size_t added = addPathsExpandingPlaylists(pl, {L"C:\\a.mp3", list, L"C:\\d.mp3"});
    CHECK(added == 4);
    CHECK(pl.size() == 5);
    if (pl.size() < 5) return;
    CHECK_WEQ(pl.at(0).path, L"C:\\existing.mp3");
    CHECK_WEQ(pl.at(1).path, L"C:\\a.mp3");
    CHECK_WEQ(pl.at(2).path, L"C:\\b.mp3");
    CHECK_WEQ(pl.at(3).path, L"C:\\c.mp3");
    CHECK_WEQ(pl.at(4).path, L"C:\\d.mp3");
}

void test_add_expands_m3u_and_pls() {
    const std::wstring m3u = writeTemp(L"e.m3u", "C:\\one.mp3\n");
    const std::wstring pls = writeTemp(L"e.pls", "[playlist]\nFile1=C:\\two.mp3\n");
    Playlist pl;
    CHECK(addPathsExpandingPlaylists(pl, {m3u, pls}) == 2);
    if (pl.size() == 2) {
        CHECK_WEQ(pl.at(0).path, L"C:\\one.mp3");
        CHECK_WEQ(pl.at(1).path, L"C:\\two.mp3");
    }
}

void test_add_unreadable_or_empty_playlist_adds_nothing() {
    Playlist pl;
    CHECK(addPathsExpandingPlaylists(pl, {(tempDir() / L"nope.xspf").wstring()}) == 0);
    CHECK(addPathsExpandingPlaylists(pl, {writeTemp(L"empty.xspf", xspf(""))}) == 0);
    CHECK(pl.empty());
}


// ---- "open playlist replaces the list" building blocks -----------------------------------------
// MainWindow::openPlaylistFile loads into a fresh Playlist, bails out if nothing was loaded, and
// otherwise move-assigns it over the live list. These tests pin down that contract.

void test_patterns_cover_every_playlist_extension() {
    const std::wstring patterns = playlistFilePatterns();
    for (const wchar_t* ext : {L".m3u", L".m3u8", L".pls", L".xspf"}) {
        CHECK(patterns.find(std::wstring(L"*") + ext) != std::wstring::npos);
        CHECK(isPlaylistFile(std::wstring(L"x") + ext));
    }
    CHECK(patterns.find(L"*.mp3") == std::wstring::npos);
}

void test_load_into_fresh_playlist_has_no_current_track() {
    Playlist fresh;
    CHECK(addPathsExpandingPlaylists(fresh, {g_dataDir + L"/sample.xspf"}) == 3);
    CHECK(fresh.current() == -1);
}

void test_duplicate_tracks_are_all_kept() {
    // Real exported playlists repeat tracks; every <track> must become an entry.
    const std::wstring list = writeTemp(
        L"dup.xspf", xspf(trackWithLocation("C:/a.mp3") + trackWithLocation("C:/a.mp3") + trackWithLocation("C:/a.mp3")));
    Playlist pl;
    CHECK(addPathsExpandingPlaylists(pl, {list}) == 3);
}

void test_replace_swaps_contents_and_resets_current() {
    Playlist live;
    live.add(L"C:\\old1.mp3");
    live.add(L"C:\\old2.mp3");
    live.setCurrent(1);

    Playlist loaded;
    CHECK(addPathsExpandingPlaylists(loaded, {g_dataDir + L"/sample.xspf"}) == 3);
    live = std::move(loaded);

    CHECK(live.size() == 3);
    CHECK(live.current() == -1);
    if (live.size() == 3) CHECK_WEQ(live.at(1).path, L"spotify:track:0lnKVyIOkwBarrfX1IlMDY");
    // the new list is usable straight away
    live.setCurrent(0);
    CHECK(live.current() == 0);
    CHECK(live.next(false, false) == 1);
}

void test_failed_load_leaves_loaded_empty_so_live_list_is_kept() {
    Playlist live;
    live.add(L"C:\\keep.mp3");
    Playlist loaded;
    const size_t n = addPathsExpandingPlaylists(loaded, {(tempDir() / L"missing.xspf").wstring()});
    CHECK(n == 0);
    CHECK(loaded.empty());
    if (n != 0) live = std::move(loaded);  // mirrors the guard in openPlaylistFile
    CHECK(live.size() == 1);
}

void test_a_loaded_list_can_be_saved_and_reloaded_as_pls() {
    Playlist pl;
    CHECK(addPathsExpandingPlaylists(pl, {g_dataDir + L"/sample.xspf"}) == 3);
    const std::wstring out = (tempDir() / L"converted.pls").wstring();
    CHECK(savePlaylistFile(out, pl));
    std::vector<std::wstring> paths;
    CHECK(loadPlaylistFile(out, paths));
    CHECK(paths.size() == 3);
    if (paths.size() == 3) CHECK_WEQ(paths[1], L"spotify:track:0lnKVyIOkwBarrfX1IlMDY");
}

// ---- runner -------------------------------------------------------------------------------

struct Test {
    const char* name;
    std::function<void()> fn;
};

#define T(fn) {#fn, fn}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc > 1) g_dataDir = argv[1];
    const std::vector<Test> tests = {
        T(test_xspf_percent_encoded_path_without_scheme),
        T(test_xspf_file_uri),
        T(test_xspf_utf8_percent_escapes),
        T(test_xspf_raw_utf8_in_location),
        T(test_xspf_relative_path_resolved_against_playlist_folder),
        T(test_xspf_spotify_uri),
        T(test_xspf_stream_url_untouched),
        T(test_xspf_xml_entities),
        T(test_xspf_metadata),
        T(test_xspf_stream_gets_artist_title),
        T(test_xspf_title_without_creator),
        T(test_xspf_missing_metadata_gives_defaults),
        T(test_xspf_bad_duration_is_ignored),
        T(test_xspf_fields_do_not_leak_between_tracks),
        T(test_xspf_track_without_location_is_skipped),
        T(test_xspf_empty_location_is_skipped),
        T(test_xspf_tracklist_element_is_not_a_track),
        T(test_xspf_track_with_attributes_and_mixed_case),
        T(test_xspf_order_is_preserved),
        T(test_xspf_utf8_bom_is_skipped),
        T(test_xspf_malformed_does_not_crash),
        T(test_xspf_fixture_file),
        T(test_xspf_loadPlaylistFile_returns_paths_only),
        T(test_extension_is_case_insensitive),
        T(test_m3u_basic),
        T(test_m3u_extinf),
        T(test_m3u_spotify_and_url),
        T(test_gdrive_entries_survive_every_format),
        T(test_pls_basic_and_order),
        T(test_missing_file_returns_false),
        T(test_save_then_load_roundtrip_m3u8),
        T(test_isPlaylistFile),
        T(test_add_expands_xspf_with_metadata),
        T(test_add_mixes_plain_files_and_playlists_in_order),
        T(test_add_expands_m3u_and_pls),
        T(test_add_unreadable_or_empty_playlist_adds_nothing),
        T(test_patterns_cover_every_playlist_extension),
        T(test_load_into_fresh_playlist_has_no_current_track),
        T(test_duplicate_tracks_are_all_kept),
        T(test_replace_swaps_contents_and_resets_current),
        T(test_failed_load_leaves_loaded_empty_so_live_list_is_kept),
        T(test_a_loaded_list_can_be_saved_and_reloaded_as_pls),
    };

    int failedTests = 0;
    for (const auto& t : tests) {
        g_current = t.name;
        const int before = g_failures;
        try {
            t.fn();
        } catch (const std::exception& e) {
            fail(__FILE__, __LINE__, std::string("unexpected exception: ") + e.what());
        } catch (...) {
            fail(__FILE__, __LINE__, "unexpected exception");
        }
        const bool ok = g_failures == before;
        if (!ok) ++failedTests;
        std::cout << (ok ? "  [ OK ] " : "  [FAIL] ") << t.name << "\n";
    }
    std::error_code ec;
    fs::remove_all(tempDir(), ec);
    std::cout << "\n" << (tests.size() - (size_t)failedTests) << "/" << tests.size() << " tests passed (" << g_checks
              << " checks)\n";
    return failedTests == 0 ? 0 : 1;
}
