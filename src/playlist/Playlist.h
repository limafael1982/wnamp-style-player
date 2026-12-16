#pragma once
#include <functional>
#include <random>
#include <set>
#include <string>
#include <vector>

struct PlaylistEntry {
    std::wstring path, title;
    // Filled from the file's tags (see applyTags); empty if unknown. `title` above is the display
    // text ("artist - title"), `tagTitle` is the bare title tag.
    std::wstring artist, album, tagTitle;
    int trackNum = 0;          // 0 = unknown
    std::wstring imageUrl;     // cover URL for streaming entries (Spotify); local files look it up when saving
    double durationSec = -1;  // -1 = unknown
    bool needsTags = false;   // title is still the file name; the file's tags have not been read yet
};

// Plain playlist model (UI thread only).
class Playlist {
public:
    void add(const std::wstring& path, const std::wstring& title = std::wstring());  // title defaults to the file name without extension
    void addMany(const std::vector<std::wstring>& paths);
    // Adds entries read from a playlist file, keeping their names and metadata (local files still get their tags read).
    void addEntries(const std::vector<PlaylistEntry>& entries);
    void setPath(size_t index, const std::wstring& path);
    void setDisplayTitle(size_t index, const std::wstring& title);
    // Called by add() for every local file added without a title, so its tags can be read.
    void setTagRequest(std::function<void(const std::wstring& path)> request) { tagRequest_ = std::move(request); }
    // Result of such a request: shows "artist - title" (or just the title) on every matching entry.
    // Without a title tag the file name stays. Returns true if anything visible changed.
    bool applyTags(const std::wstring& path, const std::wstring& artist, const std::wstring& title, double durationSec,
                   const std::wstring& album = std::wstring(), int trackNum = 0);
    void clear();
    void removeAt(size_t index);  // keeps current() pointing at the same track

    size_t size() const { return entries_.size(); }
    bool empty() const { return entries_.empty(); }
    const PlaylistEntry& at(size_t index) const { return entries_[index]; }
    const std::vector<PlaylistEntry>& entries() const { return entries_; }

    int current() const { return current_; }  // -1 = none
    void setCurrent(int index);               // out-of-range -> -1

    // These only compute the index; the caller starts it and calls setCurrent().
    int next(bool shuffle, bool repeat);  // -1 = end of list
    int prev(bool shuffle);

    void setDuration(size_t index, double seconds);
    // For entries whose metadata is known up front (Spotify, streams): sets artist/album/bare title.
    void setMeta(size_t index, const std::wstring& artist, const std::wstring& album, const std::wstring& title,
                 int trackNum = 0, const std::wstring& imageUrl = std::wstring());

    // Reordering. All of these keep current() pointing at the same track.
    void sortByTitle();
    void sortByPath();
    void sortByFilename();
    void reverse();
    // Moves every selected row one step up (delta<0) or down (delta>0). Updates `sel` to the new
    // positions and keeps current() on the same track. Returns false if the block is already at the edge.
    bool moveSelected(std::set<int>& selected, int delta);
    void randomize();

    std::vector<std::wstring> paths() const;

private:
    int randomOther();
    void reorder(const std::vector<size_t>& perm);  // new[i] = old[perm[i]]

    std::vector<PlaylistEntry> entries_;
    std::function<void(const std::wstring&)> tagRequest_;
    int current_ = -1;
    std::mt19937 rng_{std::random_device{}()};
};
