# Wnamp Style Player

A native Windows desktop music player, written in C++, that loads classic **Winamp 2** skins
(`.wsz`). No Qt, no web tech, no Electron — just Win32, GDI and GStreamer.

![icon](resources/app.ico)

This is a personal/hobby project. It is **not affiliated with, endorsed by, or associated with
Winamp or Nullsoft**. It reads the public Winamp 2 skin format; no Winamp/Nullsoft code or
assets are included. [Webamp](https://github.com/captbaritone/webamp) (MIT) and
[XMMS Resuscitated](https://gitlab.com/cschalle/xmms-resuscitated) (GPL) were used only as
references for sprite layout/behavior — no code was copied from either.

## Features

- Loads and renders classic Winamp 2 `.wsz` skins at an integer scale, per-pixel-alpha shaped
  window (via `region.txt`), DPI-aware
- Plays anything GStreamer can decode (MP3, FLAC, OGG, WAV, AAC, …), with gapless playback
  between tracks, plus shuffle and repeat
- Drag and drop files or folders onto the main or playlist window to add them (drop a `.wnskn`/`.wsz`
  skin to apply it)
- Playlist window: add files/folders, remove, select all/none/invert, sort by title, file name
  or path, randomize or reverse the list, multi-select and drag-and-drop reordering;
  save/load `.m3u`/`.m3u8`/`.pls`/`.xspf`. Entries are tagged `[Local]`, `[Radio]` or `[Spotify]`
- 10-band equalizer window with presets (Rock, Pop, Classical, Club, Techno, …) and a response curve
- Spectrum analyzer and position/volume/balance sliders synced to actual playback
- Internet radio: a window with your stations (Jumbo Radio and Tempo FM to start with) and the SomaFM
  channels, each with *Play now* and *Append to playlist* (starts only if nothing is playing),
  and any direct stream URL (paste one from the clipboard)
- Music library: a SQLite database of your music folders with instant search (see below)
- Spotify (Premium): search and play tracks, browse your playlists or public ones (see below)
- Skin browser for switching skins without restarting; add new `.wnskn`/`.wsz`/`.zip` skins from it
- `.wnskn` skins (Wnamp's own format): a zip read like a `.wsz`, plus extra files. `library.bmp` (same layout as
  `pledit.bmp`, plus search-box buttons; see `src/skin/SpritesLib.h`) makes the Library window draw its frame, title,
  scroll bar, search box and rows from the skin, and `libfont.bmp` + `libfont.txt` give it its own bitmap font (capitals,
  accented capitals; independent of `text.bmp`); skins without them get an ordinary window frame / system font. `python tools/make_library_skin.py SRC.wsz OUT.wnskn` builds one from a classic skin
- Settings window (**Alt+S**) with Skin, Behavior, Library and Spotify pages
- Optional system tray icon, *always on top*, and *keep running in the background when the
  window is closed*
- Persistent settings (skin, volume, EQ, shuffle/repeat, window positions) in `%APPDATA%\wnamp`

## Keyboard shortcuts

| Key | Action |
| --- | --- |
| Z / X / C / V / B | Previous / Play / Pause / Stop / Next |
| ↑ / ↓ (or mouse wheel) | Volume up / down |
| ← / → | Seek 5 seconds back / forward |
| Alt+E | Playlist editor |
| Alt+G | Equalizer |
| Alt+L | Music library |
| Alt+S | Settings |

In the playlist: Enter plays the selected track, Delete removes it, and the arrow keys,
Home/End and Page Up/Down move the selection.

## Build

Requires Visual Studio 2022 (MSVC), CMake, and the
[official GStreamer MSVC development + runtime installers](https://gstreamer.freedesktop.org/download/)
(x86_64, matching your build arch).

```powershell
.\build.ps1          # configures + builds build\Release\wnamp.exe
.\run.ps1             # runs it with the default skin
.\make_shortcut.ps1   # creates a Desktop shortcut (after a build)
.\runUT.ps1           # builds + runs the unit tests (tests\; needs no GStreamer)
```

`build.ps1` looks for the GStreamer SDK via the `GSTREAMER_1_0_ROOT_MSVC_X86_64` environment
variable, a `-GStreamerRoot` argument, or `local.config.ps1` (see `local.config.ps1` — gitignored,
machine-specific paths). Without a GStreamer SDK it still builds with `-DWNAMP_GSTREAMER=OFF`,
using a no-op audio engine (skins load and the UI works, but nothing plays).

miniz is fetched automatically via CMake `FetchContent` on first configure (needs network).

## Music library

Click the logo corner at the bottom right of the main window (or press **Alt+L**, or use the main
menu > *Music library...*) to open the library window, modeled on Strawberry's Collection tab:

- The tree lists Artist > Album > Song with a letter header per initial.
- Type in the search box to filter as you type. Every word must match the artist, album, title,
  genre or file name; accents and case are ignored ("beyonce" finds "Beyoncé").
- **Double-click** (or Enter) a song to add it to the playlist (it starts playing if nothing is playing).
  Double-clicking an album or artist adds all of its songs that match the current search.
- The gear button adds or removes music folders and rescans.

Music folders can also be managed in **Settings > Library**: add or remove folders, *Update library
now* (reads only new or changed files), *Full rescan* (re-reads every file), and two options that work like
Strawberry's collection settings:

- *Monitor the folders and update the library automatically*: the folders are watched with Windows change
  notifications; two seconds after the last change they are rescanned incrementally (so copying an album in
  shows up by itself). The library is also rescanned once a day while the player runs.
- *Scan the folders when Wnamp starts*.

On the first run the library is built from your Windows *Music* folder. The folder list is stored in
`settings.ini`; the database is `%APPDATA%\wnamp\library.db` (SQLite, WAL mode). Folders are rescanned in
the background at start-up (unless turned off); only new or changed files are read again (tags via GStreamer's
GstDiscoverer, so this needs the GStreamer build; without it file names are used as titles).

SQLite is fetched as the public-domain amalgamation on the first CMake configure. If that download is
blocked, unzip an amalgamation from <https://www.sqlite.org/download.html> and configure with
`-DWNAMP_SQLITE_DIR=<folder containing sqlite3.c>`.

## Spotify (Premium)

Main menu > **Spotify...** opens a window with two tabs: **Tracks** (search, double-click to play) and
**Playlists** (your own playlists, or a public playlist search; open one to play a track or *Play all*).
*Append to playlist* adds the selected track without interrupting playback; it starts only if nothing is playing.
Playlists need the `playlist-read-private` permission, so reconnect in Settings > Spotify once after updating.
Playback uses the `spotifyaudiosrc` element from gst-plugins-rs, so your GStreamer runtime must
include `gstspotify.dll` (the Strawberry MSVC build does). One-time setup:

1. Create an app at <https://developer.spotify.com/dashboard> (the owner needs Premium).
2. Add `http://127.0.0.1:8898/callback` as a Redirect URI, and add your own Spotify account under
   *User Management*.
3. In Wnamp: Settings > Spotify, paste the app's Client ID and click *Connect to Spotify*.

The player never sees your Spotify password. The browser login returns an OAuth token; only the
refresh token is stored, encrypted with Windows DPAPI in `%APPDATA%\wnamp\spotify.dat`.

## Layout

- `src/audio/` — the `IEngine` interface plus the GStreamer and null engine implementations.
  This is the **only** part of the codebase that includes GStreamer headers; the UI talks to
  engines only through `IEngine`.
- `src/skin/` — `.wsz`/`.wnskn` loader (miniz + WIC), `region.txt` parser, sprite rectangles for every
  skin window.
- `src/ui/` — the layered main window, equalizer, playlist, library, settings, radio, Spotify and skin
  browser windows.
- `src/library/` — the music library: `LibraryDb` (SQLite schema, search, queries; no Win32), `Library` (background folder scanner).
- `src/playlist/` — playlist model and `.m3u`/`.m3u8`/`.pls`/`.xspf` I/O.
- `src/net/` — a small WinHTTP client and the SomaFM channel-list/stream-resolution code.
- `src/radio/` — the radio station type and the built-in stations (`Stations.h`).
- `src/spotify/` — Spotify login (OAuth + PKCE through the browser), track/playlist search and playlist reading.
- `src/settings/` — persistent settings.
- `tests/` — unit tests (playlist I/O).
- `tools/make_default_skin.py` — generates the original default skin shipped in `data/`.

## License

MIT — see [LICENSE](LICENSE).
