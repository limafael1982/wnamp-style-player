#include "audio/ITagReader.h"

#ifdef WNAMP_HAVE_GSTREAMER
#include <gst/gst.h>
#include <gst/pbutils/pbutils.h>

#include <windows.h>

#include <filesystem>
#endif

#ifdef WNAMP_HAVE_GSTREAMER
namespace {

std::string toUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring fromUtf8(const char* utf8) {
    const int len = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (len <= 1) return {};
    std::wstring out(size_t(len - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out.data(), len);
    return out;
}

class GstTagReader final : public ITagReader {
public:
    GstTagReader() {
        gst_init(nullptr, nullptr);  // no-op when the engine already initialised GStreamer
        GError* err = nullptr;
        discoverer_ = gst_discoverer_new(5 * GST_SECOND, &err);
        if (err) g_error_free(err);
    }
    ~GstTagReader() override {
        if (discoverer_) g_object_unref(discoverer_);
    }

    bool read(const std::wstring& path, FileTags& out) override {
        if (!discoverer_) return false;
        GError* err = nullptr;
        gchar* uri = gst_filename_to_uri(toUtf8(path).c_str(), &err);
        if (err) g_error_free(err);
        if (!uri) return false;

        err = nullptr;
        GstDiscovererInfo* info = gst_discoverer_discover_uri(discoverer_, uri, &err);
        g_free(uri);
        if (err) g_error_free(err);
        if (!info) return false;

        bool ok = false;
        if (gst_discoverer_info_get_result(info) == GST_DISCOVERER_OK) {
            ok = true;
            const gint64 durationNs = gst_discoverer_info_get_duration(info);
            if (durationNs > 0) out.durationSec = double(durationNs) / GST_SECOND;
            if (const GstTagList* tags = gst_discoverer_info_get_tags(info)) readTags(tags, out);

            if (GList* audio = gst_discoverer_info_get_audio_streams(info)) {
                auto* a = GST_DISCOVERER_AUDIO_INFO(audio->data);
                guint bitrate = gst_discoverer_audio_info_get_bitrate(a);
                if (!bitrate) bitrate = gst_discoverer_audio_info_get_max_bitrate(a);
                out.bitrateKbps = int(bitrate / 1000);
                gst_discoverer_stream_info_list_free(audio);
            }
            if (out.bitrateKbps <= 0 && out.durationSec > 0) {  // average bitrate from size / duration
                std::error_code ec;
                const auto bytes = std::filesystem::file_size(path, ec);
                if (!ec && bytes > 0) out.bitrateKbps = int(double(bytes) * 8.0 / out.durationSec / 1000.0 + 0.5);
            }
        }
        g_object_unref(info);
        return ok;
    }

private:
    static void readString(const GstTagList* tags, const char* tag, std::wstring& dst) {
        gchar* value = nullptr;
        if (gst_tag_list_get_string(tags, tag, &value) && value) {
            dst = fromUtf8(value);
            g_free(value);
        }
    }

    static void readTags(const GstTagList* tags, FileTags& out) {
        readString(tags, GST_TAG_TITLE, out.title);
        readString(tags, GST_TAG_ARTIST, out.artist);
        readString(tags, GST_TAG_ALBUM_ARTIST, out.albumArtist);
        readString(tags, GST_TAG_ALBUM, out.album);
        readString(tags, GST_TAG_GENRE, out.genre);

        guint n = 0;
        if (gst_tag_list_get_uint(tags, GST_TAG_TRACK_NUMBER, &n)) out.track = int(n);
        if (gst_tag_list_get_uint(tags, GST_TAG_ALBUM_VOLUME_NUMBER, &n)) out.disc = int(n);

        GstDateTime* dt = nullptr;
        if (gst_tag_list_get_date_time(tags, GST_TAG_DATE_TIME, &dt) && dt) {
            if (gst_date_time_has_year(dt)) out.year = gst_date_time_get_year(dt);
            gst_date_time_unref(dt);
        } else {
            GDate* date = nullptr;
            if (gst_tag_list_get_date(tags, GST_TAG_DATE, &date) && date) {
                if (g_date_valid(date)) out.year = int(g_date_get_year(date));
                g_date_free(date);
            }
        }
    }

    GstDiscoverer* discoverer_ = nullptr;
};

}  // namespace

std::unique_ptr<ITagReader> createTagReader() { return std::make_unique<GstTagReader>(); }

#else  // built without GStreamer: nothing can read tags; the scanner falls back to file names

namespace {
class NullTagReader final : public ITagReader {
public:
    bool read(const std::wstring&, FileTags&) override { return false; }
};
}  // namespace

std::unique_ptr<ITagReader> createTagReader() { return std::make_unique<NullTagReader>(); }

#endif
