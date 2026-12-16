#pragma once
// Reads the tags of a local audio file (used by the music library scanner). Like IEngine this header
// has no GStreamer types; the implementation lives in TagReader.cpp, inside src/audio/.
#include <memory>
#include <string>

struct FileTags {
    std::wstring title, artist, albumArtist, album, genre;
    int track = -1, disc = -1, year = -1;
    double durationSec = 0;
    int bitrateKbps = 0;
};

class ITagReader {
public:
    virtual ~ITagReader() = default;
    // Fills `out` and returns true if the file could be probed (tags may still be empty).
    // Blocking; one reader must not be used from two threads at once.
    virtual bool read(const std::wstring& path, FileTags& out) = 0;
};

// GStreamer (GstDiscoverer) based reader, or a stub that always fails when built without GStreamer.
std::unique_ptr<ITagReader> createTagReader();
