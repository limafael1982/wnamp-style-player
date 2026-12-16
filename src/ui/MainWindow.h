#pragma once
#include <windows.h>
#include <shellapi.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <functional>
#include <map>
#include <set>

#include "audio/IEngine.h"
#include "radio/RadioMenu.h"
#include "gdrive/GoogleDrive.h"
#include "ui/DriveBrowserWindow.h"
#include "library/Library.h"
#include "playlist/Playlist.h"
#include "playlist/TagLoader.h"
#include "settings/Settings.h"
#include "spotify/SpotifyApi.h"
#include "spotify/SpotifyAuth.h"
#include "ui/EqWindow.h"
#include "ui/PlaylistWindow.h"
#include "skin/Skin.h"
#include "skin/Sprites.h"

// Main player window: a layered (per-pixel alpha) popup window that draws the
// skin at an integer scale and is shaped by region.txt. Buttons, toggles and
// sliders share one control table used for drawing and hit-testing.
class MainWindow {
public:
    explicit MainWindow(IEngine& engine);
    ~MainWindow();
    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    bool create(HINSTANCE hinst);
    void show();
    bool loadSkin(const std::wstring& path, std::wstring& err);
    HWND hwnd() const { return hwnd_; }

    // Persistence: call setSettings() + applySettings() after create(), before show().
    void setSettings(Settings* s) { settings_ = s; }
    void applySettings();
    // Files and/or folders (e.g. from the command line); folders are scanned recursively.
    void addInitialFiles(const std::vector<std::wstring>& paths, bool play);

private:
    enum class Ctl {
        None, Menu, Minimize, Shade, Close,
        Prev, Play, Pause, Stop, Next, Eject,
        Shuffle, Repeat, Eq, Playlist, Library,
        Position, Volume, Balance,
    };
    enum class Kind { Button, Toggle, Slider };
    enum : unsigned { kNormal = 1, kShade = 2, kBoth = 3 };  // which window mode shows a control

    struct ControlDef {
        Ctl id;
        Kind kind;
        unsigned modes;
        const wchar_t* sheet;
        Rect dst;
        Rect up, down;      // buttons/toggles (toggle: "off" sprites)
        Rect upOn, downOn;  // toggles only
    };
    static const ControlDef* controlTable(size_t& count);

    static LRESULT CALLBACK ThunkProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT proc(HWND, UINT, WPARAM, LPARAM);

    unsigned currentMode() const { return shade_ ? kShade : kNormal; }
    const ControlDef* hitControl(int skinX, int skinY) const;
    const ControlDef* findDef(Ctl id) const;
    bool toggleState(Ctl id) const;
    void activate(Ctl id);
    void beginSliderDrag(const ControlDef& d, int skinX);
    void updateSlider(Ctl id, int skinX);
    void windowPixelToSkin(POINT clientPt, int& sx, int& sy) const;

    void setScaleFromDpi(UINT dpi);
    void resizeWindowAndSurface();
    void applyRegion();
    void render();      // coalesced: draws now, then at most once per ~16 ms
    void renderNow();
    void drawText(const std::wstring& text, int x, int y, int clipX0, int clipX1, int scrollPx);
    void drawSongInfo();
    void refreshTrackInfo();
    double position();   // cached engine queries (refreshed at most every ~100 ms)
    double duration();
    void playIndex(int index);
    // Opens and plays playlist_[index] right away. `openPath`, when given, is what the engine opens instead
    // of the entry's own path (the downloaded copy of a Google Drive song).
    void startIndex(int index, const std::wstring& openPath = std::wstring());
    // Spotify ids that come from other apps can be unplayable in the account's country; the API gives the
    // playable (relinked) id, as it does for search results. Calls `done` (UI thread) when that is settled.
    void resolveSpotifyEntry(const std::wstring& uri, std::function<void()> done);
    // Playlists saved before names were kept have bare spotify: ids; this looks their names up, one at a time.
    void fillSpotifyNames();
    void doPlay();
    void togglePlaylist();
    void toggleEq();
    void showMenu();
    void showRadioMenu();
    void openSpotifySearch();
    void initLibrary();
    void applyLibraryDirs(const std::vector<std::wstring>& dirs);
    void openLibrary();
    void addLibrarySongs(const std::vector<std::wstring>& paths);
    void playSpotifyTrack(const spotify::Track& track);
    void playSpotifyTracks(const std::vector<spotify::Track>& tracks);
    // Gets a fresh Spotify access token on a worker thread, hands it to the engine, then calls
    // `done` on the UI thread (ok=false: `error` says why). `done` may be empty.
    void refreshSpotifyToken(int minRemainingSec, std::function<void(bool ok, const std::wstring& error)> done);
    void openSettingsWindow();
    void updateTrayIcon();
    void showTrayContextMenu();
    void runAsync(std::function<void()> work, std::function<void()> done);
    void playUrl(const std::wstring& url, const std::wstring& title);
    void setVolumeUi(float v);
    bool onKey(WPARAM vk, bool alt);
    void savePlaylist();
    void saveSettings();
    bool updateVis();
    void drawVis();
    void fillRect(int x, int y, int w, int h, uint32_t argb);
    void requeueNext();
    std::set<std::wstring> spotifyResolved_;                                    // ids already checked (or from search)
    std::map<std::wstring, std::vector<std::function<void()>>> spotifyWaiters_;  // lookups in flight
    unsigned playSerial_ = 0;  // bumps per playIndex so a late Spotify lookup cannot start an old request
    void layoutDocked();
    void onEngineEvent(EngineEvent e);
    void addToPlaylistAndPlay(const std::vector<std::wstring>& paths);
    void openPlaylistFile(const std::wstring& path);  // replaces the playlist with the file's entries and plays the first
    void updateMarqueeTimer();
    void blit(const Image& img, const Rect& src, int dx, int dy);
    void drawControls();
    void drawPositionBar(const ControlDef& d);
    void drawVolume(const ControlDef& d);
    void drawBalance(const ControlDef& d);
    void drawTime();
    void drawStateIndicator();

    std::unique_ptr<RadioMenu> radioMenu_;
    std::shared_ptr<spotify::Auth> spotifyAuth_;  // shared: worker threads keep it alive past this window
    // Used only for the token handed to spotifyaudiosrc; falls back to spotifyAuth_ when unset.
    std::shared_ptr<spotify::Auth> spotifyPlaybackAuth_;
    // Google Drive login, API and download cache. Shared: worker threads keep it alive past this window.
    std::shared_ptr<gdrive::GoogleDrive> drive_;
    void shutdownDrive();  // stops playback first, then deletes the downloaded songs
    void openDriveBrowser();
    void applyDriveClient();  // the user's own Google client from Settings, else the built-in one
    void addDriveSongs(const std::vector<DriveBrowserWindow::Song>& songs, bool play);
    // gdrive: entries play from a downloaded copy. These two are the copies in use (empty if none);
    // setDriveFiles() records the new ones and deletes any older copy that is no longer either.
    void setDriveFiles(const std::wstring& playing, const std::wstring& queued);
    void prefetchDrive(const std::wstring& fileId);  // downloads the next song ahead, then requeues
    std::wstring driveFilePlaying_;
    std::wstring driveFileQueued_;
    std::set<std::wstring> driveFetching_;  // file ids being downloaded ahead
    IEngine& engine_;
    HWND hwnd_ = nullptr;
    std::shared_ptr<Skin> skin_;
    int scale_ = 1;

    HDC memDC_ = nullptr;
    HBITMAP dib_ = nullptr;
    HGDIOBJ oldBmp_ = nullptr;
    uint32_t* bits_ = nullptr;
    int surfW_ = 0, surfH_ = 0;

    HINSTANCE hinst_ = nullptr;
    double posCache_ = 0, durCache_ = 0;
    ULONGLONG cacheTick_ = 0;
    float lastSentBalance_ = -2.0f;
    Settings* settings_ = nullptr;
    std::wstring skinPath_;
    bool alwaysOnTop_ = false;
    bool startEqVisible_ = false, startPlVisible_ = false;
    float visBars_[19] = {}, visPeaks_[19] = {}, visPeakVel_[19] = {};
    bool visWasActive_ = false;
    Playlist playlist_;
    std::unique_ptr<TagLoader> tagLoader_;  // reads "artist - title" for playlist rows
    std::unique_ptr<EqWindow> eqWin_;
    std::unique_ptr<PlaylistWindow> plWin_;
    int queuedIndex_ = -1;   // track handed to the engine for gapless playback
    TrackInfo trackInfo_;
    std::wstring infoText_;
    int marqueeOffset_ = 0;
    bool marqueeTimerOn_ = false;
    bool dirty_ = false;
    bool renderCooling_ = false;
    float lastSentVolume_ = -1.0f;

    bool active_ = true;
    bool shade_ = false;

    // Interaction state.
    Ctl pressed_ = Ctl::None;
    bool pressedInside_ = false;

    // Widget state (toggles are UI state only for now).
    bool shuffle_ = false, repeat_ = false, eqOn_ = false, plOn_ = false;
    float volume_ = 0.8f;    // 0..1
    float balance_ = 0.0f;   // -1..1
    bool posDragging_ = false;
    float posDrag_ = 0.0f;   // 0..1 while dragging
    int posGrab_ = 0;        // pointer offset inside the thumb, skin px

    NOTIFYICONDATAW trayIcon_{};
    bool trayIconActive_ = false;

    std::unique_ptr<library::Library> library_;  // SQLite music library + background scanner
};
