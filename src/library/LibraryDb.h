#pragma once
// SQLite-backed music library (the same idea as Strawberry's collection database: a `songs` table
// filled by scanning folders, filtered with a free-text search, grouped Artist > Album > Song).
// Strings are UTF-8. A LibraryDb object is NOT thread-safe; use one object per thread (SQLite's WAL
// mode lets the UI thread read while the scanner thread writes).
#include <cstdint>
#include <map>
#include <string>
#include <vector>

struct sqlite3;

namespace library {

struct SongRow {
    int64_t id = 0;
    std::string path;       // full file path (UTF-8)
    std::string directory;  // the library folder this file was found under
    std::string title, artist, albumArtist, album, genre;
    int track = -1, disc = -1, year = -1;
    int lengthSec = 0, bitrateKbps = 0;
    int64_t fileSize = 0, mtime = 0;
};

struct ArtistRow {
    std::string name;      // display name
    std::string key;       // case/diacritics-folded grouping key (pass back to albums()/songs())
    std::string sortKey;   // folded, without a leading "the "
    int songs = 0;
};

struct AlbumRow {
    std::string name;      // may be empty (songs without an album tag)
    std::string key;
    int year = -1;
    int songs = 0;
};

struct FileStamp {
    int64_t mtime = 0, size = 0;
    std::string directory;
};

// Lower-cases, strips accents ("Beyoncé" -> "beyonce") and is what search terms are compared with.
std::string foldForSearch(const std::string& utf8);

class LibraryDb {
public:
    LibraryDb();
    ~LibraryDb();
    LibraryDb(const LibraryDb&) = delete;
    LibraryDb& operator=(const LibraryDb&) = delete;

    // Opens (and creates) the database. Use ":memory:" for a throw-away one.
    bool open(const std::string& utf8Path, std::string& error);
    void close();
    bool isOpen() const { return db_ != nullptr; }

    // --- folders the library is built from ---------------------------------------------------
    std::vector<std::string> directories();
    // Makes the stored list equal to `dirs`; songs of folders that disappeared are deleted.
    bool setDirectories(const std::vector<std::string>& dirs);

    // --- writing (scanner) -------------------------------------------------------------------
    std::map<std::string, FileStamp> fileStamps();  // every known file: path -> mtime/size/folder
    void begin();
    void commit();
    bool upsertSong(const SongRow& song);
    bool removeSong(const std::string& path);

    // --- reading (UI) ------------------------------------------------------------------------
    int64_t songCount();
    // `filter` is the search box text: whitespace separated terms, all of which must occur in
    // the artist, album artist, album, title, genre or file name. Empty = everything.
    std::vector<ArtistRow> artists(const std::string& filter);
    std::vector<AlbumRow> albums(const std::string& artistKey, const std::string& filter);
    // albumKey == nullptr: every song of the artist.
    std::vector<SongRow> songs(const std::string& artistKey, const std::string* albumKey, const std::string& filter);

private:
    bool exec(const char* sql);

    sqlite3* db_ = nullptr;
};

}  // namespace library
