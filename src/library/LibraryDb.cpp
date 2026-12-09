#include "library/LibraryDb.h"

#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <set>

#include "library/Utf.h"

#ifdef _WIN32
#pragma comment(lib, "normaliz.lib")
#endif

namespace library {

namespace {

// Thin RAII wrapper around a prepared statement.
class Stmt {
public:
    Stmt(sqlite3* db, const std::string& sql) {
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &s_, nullptr) != SQLITE_OK) s_ = nullptr;
    }
    ~Stmt() { if (s_) sqlite3_finalize(s_); }
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;
    explicit operator bool() const { return s_ != nullptr; }

    void bindText(int i, const std::string& v) { sqlite3_bind_text(s_, i, v.c_str(), int(v.size()), SQLITE_TRANSIENT); }
    void bindInt(int i, int64_t v) { sqlite3_bind_int64(s_, i, v); }
    bool row() { return s_ && sqlite3_step(s_) == SQLITE_ROW; }
    bool run() { return s_ && sqlite3_step(s_) == SQLITE_DONE; }
    std::string text(int i) const {
        const unsigned char* t = sqlite3_column_text(s_, i);
        return t ? std::string(reinterpret_cast<const char*>(t), size_t(sqlite3_column_bytes(s_, i))) : std::string();
    }
    int64_t integer(int i) const { return sqlite3_column_int64(s_, i); }

private:
    sqlite3_stmt* s_ = nullptr;
};

constexpr const char* kSongColumns =
    "id, path, directory, title, artist, albumartist, album, genre, track, disc, year, length, bitrate, filesize, mtime";

SongRow readSong(const Stmt& q) {
    SongRow s;
    s.id = q.integer(0);
    s.path = q.text(1);
    s.directory = q.text(2);
    s.title = q.text(3);
    s.artist = q.text(4);
    s.albumArtist = q.text(5);
    s.album = q.text(6);
    s.genre = q.text(7);
    s.track = int(q.integer(8));
    s.disc = int(q.integer(9));
    s.year = int(q.integer(10));
    s.lengthSec = int(q.integer(11));
    s.bitrateKbps = int(q.integer(12));
    s.fileSize = q.integer(13);
    s.mtime = q.integer(14);
    return s;
}

// "AND search LIKE ? ESCAPE '\'" for every whitespace separated term of the (folded) filter.
struct FilterSql {
    std::string sql;
    std::vector<std::string> args;
};

FilterSql buildFilter(const std::string& filter) {
    FilterSql f;
    const std::string folded = foldForSearch(filter);
    size_t i = 0;
    while (i < folded.size()) {
        while (i < folded.size() && std::isspace(static_cast<unsigned char>(folded[i]))) ++i;
        const size_t start = i;
        while (i < folded.size() && !std::isspace(static_cast<unsigned char>(folded[i]))) ++i;
        if (i == start) break;
        std::string pattern = "%";
        for (size_t k = start; k < i; ++k) {
            const char c = folded[k];
            if (c == '%' || c == '_' || c == '\\') pattern += '\\';
            pattern += c;
        }
        pattern += '%';
        f.sql += " AND search LIKE ? ESCAPE '\\'";
        f.args.push_back(std::move(pattern));
    }
    return f;
}

std::string sortKeyFor(const std::string& foldedName) {
    if (foldedName.rfind("the ", 0) == 0 && foldedName.size() > 4) return foldedName.substr(4);
    return foldedName;
}

std::string fileStem(const std::string& path) {
    size_t slash = path.find_last_of("/\\");
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) name.resize(dot);
    return name;
}

}  // namespace

std::string foldForSearch(const std::string& s) {
    if (s.empty()) return {};
#ifdef _WIN32
    std::wstring w = fromUtf8(s);
    // Decompose (so "é" becomes "e" + a combining accent), drop the accents, lower-case.
    const int need = NormalizeString(NormalizationKD, w.c_str(), int(w.size()), nullptr, 0);
    if (need > 0) {
        std::wstring d(size_t(need), L'\0');
        const int got = NormalizeString(NormalizationKD, w.c_str(), int(w.size()), d.data(), need);
        if (got > 0) {
            d.resize(size_t(got));
            w = std::move(d);
        }
    }
    std::wstring out;
    out.reserve(w.size());
    for (wchar_t c : w)
        if (c < 0x0300 || c > 0x036F) out.push_back(c);
    if (!out.empty()) CharLowerBuffW(out.data(), DWORD(out.size()));
    return toUtf8(out);
#else
    std::string out = s;  // portable fallback (unit tests): ASCII lower-casing only
    for (char& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
    return out;
#endif
}

LibraryDb::LibraryDb() = default;
LibraryDb::~LibraryDb() { close(); }

bool LibraryDb::exec(const char* sql) { return db_ && sqlite3_exec(db_, sql, nullptr, nullptr, nullptr) == SQLITE_OK; }

bool LibraryDb::open(const std::string& utf8Path, std::string& error) {
    close();
    if (sqlite3_open_v2(utf8Path.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
                        nullptr) != SQLITE_OK) {
        error = db_ ? sqlite3_errmsg(db_) : "out of memory";
        close();
        return false;
    }
    sqlite3_busy_timeout(db_, 5000);
    exec("PRAGMA journal_mode=WAL");  // readers (UI) and the scanner's writes do not block each other
    exec("PRAGMA synchronous=NORMAL");

    // Same shape as Strawberry's `songs` table, cut down to what this player needs.
    const bool ok =
        exec("CREATE TABLE IF NOT EXISTS directories (path TEXT PRIMARY KEY NOT NULL)") &&
        exec("CREATE TABLE IF NOT EXISTS songs ("
             " id INTEGER PRIMARY KEY,"
             " path TEXT NOT NULL UNIQUE,"
             " directory TEXT NOT NULL DEFAULT '',"
             " title TEXT NOT NULL DEFAULT '',"
             " artist TEXT NOT NULL DEFAULT '',"
             " albumartist TEXT NOT NULL DEFAULT '',"
             " album TEXT NOT NULL DEFAULT '',"
             " genre TEXT NOT NULL DEFAULT '',"
             " track INTEGER NOT NULL DEFAULT -1,"
             " disc INTEGER NOT NULL DEFAULT -1,"
             " year INTEGER NOT NULL DEFAULT -1,"
             " length INTEGER NOT NULL DEFAULT 0,"
             " bitrate INTEGER NOT NULL DEFAULT 0,"
             " filesize INTEGER NOT NULL DEFAULT 0,"
             " mtime INTEGER NOT NULL DEFAULT 0,"
             " effective_albumartist TEXT NOT NULL DEFAULT '',"  // album artist, else artist, else 'Unknown artist'
             " artistkey TEXT NOT NULL DEFAULT '',"              // folded effective_albumartist (grouping)
             " artistsort TEXT NOT NULL DEFAULT '',"             // artistkey without a leading 'the '
             " albumkey TEXT NOT NULL DEFAULT '',"
             " search TEXT NOT NULL DEFAULT '')") &&
        exec("CREATE INDEX IF NOT EXISTS idx_songs_artistkey ON songs(artistkey, albumkey)") &&
        exec("CREATE INDEX IF NOT EXISTS idx_songs_directory ON songs(directory)");
    if (!ok) {
        error = sqlite3_errmsg(db_);
        close();
        return false;
    }
    return true;
}

void LibraryDb::close() {
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

std::vector<std::string> LibraryDb::directories() {
    std::vector<std::string> out;
    Stmt q(db_, "SELECT path FROM directories ORDER BY path");
    while (q.row()) out.push_back(q.text(0));
    return out;
}

bool LibraryDb::setDirectories(const std::vector<std::string>& dirs) {
    if (!db_) return false;
    const std::set<std::string> wanted(dirs.begin(), dirs.end());
    const std::vector<std::string> have = directories();
    exec("BEGIN");
    for (const std::string& d : have) {
        if (wanted.count(d)) continue;
        Stmt delSongs(db_, "DELETE FROM songs WHERE directory = ?");
        delSongs.bindText(1, d);
        delSongs.run();
        Stmt delDir(db_, "DELETE FROM directories WHERE path = ?");
        delDir.bindText(1, d);
        delDir.run();
    }
    for (const std::string& d : wanted) {
        Stmt ins(db_, "INSERT OR IGNORE INTO directories(path) VALUES(?)");
        ins.bindText(1, d);
        ins.run();
    }
    return exec("COMMIT");
}

std::map<std::string, FileStamp> LibraryDb::fileStamps() {
    std::map<std::string, FileStamp> out;
    Stmt q(db_, "SELECT path, mtime, filesize, directory FROM songs");
    while (q.row()) {
        FileStamp f;
        f.mtime = q.integer(1);
        f.size = q.integer(2);
        f.directory = q.text(3);
        out.emplace(q.text(0), std::move(f));
    }
    return out;
}

void LibraryDb::begin() { exec("BEGIN"); }
void LibraryDb::commit() { exec("COMMIT"); }

bool LibraryDb::upsertSong(const SongRow& s) {
    if (!db_) return false;
    const std::string effective =
        !s.albumArtist.empty() ? s.albumArtist : (!s.artist.empty() ? s.artist : std::string("Unknown artist"));
    const std::string artistKey = foldForSearch(effective);
    const std::string albumKey = foldForSearch(s.album);
    const std::string title = s.title.empty() ? fileStem(s.path) : s.title;
    const std::string search =
        foldForSearch(effective + " " + s.artist + " " + s.album + " " + title + " " + s.genre + " " + fileStem(s.path));

    Stmt q(db_,
           "INSERT INTO songs(path, directory, title, artist, albumartist, album, genre, track, disc, year, length,"
           " bitrate, filesize, mtime, effective_albumartist, artistkey, artistsort, albumkey, search)"
           " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)"
           " ON CONFLICT(path) DO UPDATE SET directory=excluded.directory, title=excluded.title,"
           " artist=excluded.artist, albumartist=excluded.albumartist, album=excluded.album, genre=excluded.genre,"
           " track=excluded.track, disc=excluded.disc, year=excluded.year, length=excluded.length,"
           " bitrate=excluded.bitrate, filesize=excluded.filesize, mtime=excluded.mtime,"
           " effective_albumartist=excluded.effective_albumartist, artistkey=excluded.artistkey,"
           " artistsort=excluded.artistsort, albumkey=excluded.albumkey, search=excluded.search");
    if (!q) return false;
    int i = 1;
    q.bindText(i++, s.path);
    q.bindText(i++, s.directory);
    q.bindText(i++, title);
    q.bindText(i++, s.artist);
    q.bindText(i++, s.albumArtist);
    q.bindText(i++, s.album);
    q.bindText(i++, s.genre);
    q.bindInt(i++, s.track);
    q.bindInt(i++, s.disc);
    q.bindInt(i++, s.year);
    q.bindInt(i++, s.lengthSec);
    q.bindInt(i++, s.bitrateKbps);
    q.bindInt(i++, s.fileSize);
    q.bindInt(i++, s.mtime);
    q.bindText(i++, effective);
    q.bindText(i++, artistKey);
    q.bindText(i++, sortKeyFor(artistKey));
    q.bindText(i++, albumKey);
    q.bindText(i++, search);
    return q.run();
}

bool LibraryDb::removeSong(const std::string& path) {
    Stmt q(db_, "DELETE FROM songs WHERE path = ?");
    q.bindText(1, path);
    return q.run();
}

int64_t LibraryDb::songCount() {
    Stmt q(db_, "SELECT COUNT(*) FROM songs");
    return q.row() ? q.integer(0) : 0;
}

std::vector<ArtistRow> LibraryDb::artists(const std::string& filter) {
    std::vector<ArtistRow> out;
    const FilterSql f = buildFilter(filter);
    Stmt q(db_, "SELECT MIN(effective_albumartist), artistkey, MIN(artistsort), COUNT(*) FROM songs WHERE 1=1" + f.sql +
                    " GROUP BY artistkey ORDER BY MIN(artistsort), artistkey");
    for (size_t i = 0; i < f.args.size(); ++i) q.bindText(int(i) + 1, f.args[i]);
    while (q.row()) {
        ArtistRow a;
        a.name = q.text(0);
        a.key = q.text(1);
        a.sortKey = q.text(2);
        a.songs = int(q.integer(3));
        out.push_back(std::move(a));
    }
    return out;
}

std::vector<AlbumRow> LibraryDb::albums(const std::string& artistKey, const std::string& filter) {
    std::vector<AlbumRow> out;
    const FilterSql f = buildFilter(filter);
    Stmt q(db_, "SELECT MIN(album), albumkey, MAX(year), COUNT(*) FROM songs WHERE artistkey = ?" + f.sql +
                    " GROUP BY albumkey ORDER BY (albumkey = ''), albumkey");
    q.bindText(1, artistKey);
    for (size_t i = 0; i < f.args.size(); ++i) q.bindText(int(i) + 2, f.args[i]);
    while (q.row()) {
        AlbumRow a;
        a.name = q.text(0);
        a.key = q.text(1);
        a.year = int(q.integer(2));
        a.songs = int(q.integer(3));
        out.push_back(std::move(a));
    }
    return out;
}

std::vector<SongRow> LibraryDb::songs(const std::string& artistKey, const std::string* albumKey,
                                      const std::string& filter) {
    std::vector<SongRow> out;
    const FilterSql f = buildFilter(filter);
    std::string sql = std::string("SELECT ") + kSongColumns + " FROM songs WHERE artistkey = ?";
    if (albumKey) sql += " AND albumkey = ?";
    sql += f.sql;
    sql += " ORDER BY (albumkey = ''), albumkey, (disc < 0), disc, (track < 0), track, title COLLATE NOCASE";
    Stmt q(db_, sql);
    int i = 1;
    q.bindText(i++, artistKey);
    if (albumKey) q.bindText(i++, *albumKey);
    for (const std::string& a : f.args) q.bindText(i++, a);
    while (q.row()) out.push_back(readSong(q));
    return out;
}

}  // namespace library
