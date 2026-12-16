cmake_minimum_required(VERSION 3.20)
project(wnamp LANGUAGES C CXX)

if(NOT WIN32)
  message(FATAL_ERROR "This project targets native Windows (Win32) only.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# --- miniz (MIT) for .wsz (zip) reading ---------------------------------
include(FetchContent)
# miniz 3.0.2 declares cmake_minimum_required < 3.5, which CMake 4 rejects.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(AMALGAMATE_SOURCES OFF CACHE BOOL "" FORCE)
set(INSTALL_PROJECT OFF CACHE BOOL "" FORCE)
FetchContent_Declare(miniz
  GIT_REPOSITORY https://github.com/richgel999/miniz.git
  GIT_TAG        3.0.2)
FetchContent_MakeAvailable(miniz)

# --- SQLite (public-domain amalgamation) for the music library ---------------
# Downloaded on first configure, like miniz. If the download is blocked, unzip an amalgamation from
# https://www.sqlite.org/download.html anywhere and pass -DWNAMP_SQLITE_DIR=<folder containing sqlite3.c>.
set(WNAMP_SQLITE_DIR "" CACHE PATH "Folder containing sqlite3.c and sqlite3.h (skips the download)")
if(NOT WNAMP_SQLITE_DIR)
  FetchContent_Declare(sqlite_amalgamation
    URL https://www.sqlite.org/2024/sqlite-amalgamation-3450000.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(sqlite_amalgamation)
  set(WNAMP_SQLITE_DIR "${sqlite_amalgamation_SOURCE_DIR}")
endif()
add_library(sqlite3 STATIC "${WNAMP_SQLITE_DIR}/sqlite3.c")
target_include_directories(sqlite3 PUBLIC "${WNAMP_SQLITE_DIR}")
target_compile_definitions(sqlite3 PRIVATE SQLITE_THREADSAFE=1 SQLITE_OMIT_LOAD_EXTENSION=1 SQLITE_DQS=0)
if(MSVC)
  target_compile_options(sqlite3 PRIVATE /w)  # third-party code: no warnings of ours
endif()

# --- audio library: the ONLY target that sees GStreamer headers ------------
option(WNAMP_GSTREAMER "Build the GStreamer audio engine" ON)
add_library(wnamp_audio STATIC
  src/audio/IEngine.h
  src/audio/Engine.h
  src/audio/EngineFactories.h
  src/audio/Engine.cpp
  src/audio/NullEngine.cpp
  src/audio/ITagReader.h
  src/audio/TagReader.cpp)
target_include_directories(wnamp_audio PUBLIC src)
target_compile_definitions(wnamp_audio PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
if(MSVC)
  target_compile_options(wnamp_audio PRIVATE /W4 /utf-8 /permissive-)
endif()

if(WNAMP_GSTREAMER)
  # Official MSVC installer sets GSTREAMER_1_0_ROOT_MSVC_X86_64; override with -DGSTREAMER_ROOT=...
  set(GSTREAMER_ROOT "$ENV{GSTREAMER_1_0_ROOT_MSVC_X86_64}" CACHE PATH "GStreamer MSVC root")
  if(NOT GSTREAMER_ROOT OR NOT EXISTS "${GSTREAMER_ROOT}/include/gstreamer-1.0")
    message(FATAL_ERROR "GStreamer MSVC SDK not found. Install the official runtime + development "
                        "installers, or set -DGSTREAMER_ROOT=... or -DWNAMP_GSTREAMER=OFF.")
  endif()
  target_sources(wnamp_audio PRIVATE src/audio/GStreamerEngine.cpp)
  target_compile_definitions(wnamp_audio PUBLIC WNAMP_HAVE_GSTREAMER)
  target_include_directories(wnamp_audio PRIVATE
    "${GSTREAMER_ROOT}/include/gstreamer-1.0"
    "${GSTREAMER_ROOT}/include/glib-2.0"
    "${GSTREAMER_ROOT}/lib/glib-2.0/include")
  target_link_directories(wnamp_audio PUBLIC "${GSTREAMER_ROOT}/lib")
  target_link_libraries(wnamp_audio PUBLIC gstreamer-1.0 gstpbutils-1.0 gobject-2.0 glib-2.0)
endif()

# --- built-in Google Drive client ------------------------------------------------------
# The OAuth client (type "Desktop app") users sign in through, so they never need a Google Cloud
# project. Set by build.ps1 from local.config.ps1; written to a header in the build folder only.
set(WNAMP_GDRIVE_CLIENT_ID "" CACHE STRING "Built-in Google OAuth Client ID (Desktop app) for Google Drive")
set(WNAMP_GDRIVE_CLIENT_SECRET "" CACHE STRING "Built-in Google OAuth Client secret for Google Drive")
configure_file(src/gdrive/BuiltinClient.h.in "${CMAKE_BINARY_DIR}/generated/gdrive_builtin_client.h" @ONLY)
if(WNAMP_GDRIVE_CLIENT_ID)
  message(STATUS "Google Drive: built-in client configured")
else()
  message(STATUS "Google Drive: no built-in client: Connect will not work (set $GDriveClientId and $GDriveClientSecret in local.config.ps1)")
endif()

# --- app -----------------------------------------------------------------
add_executable(wnamp WIN32
  src/main.cpp
  src/skin/Skin.h
  src/skin/Skin.cpp
  src/skin/Sprites.h
  src/ui/MainWindow.h
  src/ui/MainWindow.cpp
  src/ui/MainMenu.h
  src/ui/MainMenu.cpp
  src/ui/EqWindow.h
  src/ui/EqWindow.cpp
  src/ui/PlaylistWindow.h
  src/ui/PlaylistWindow.cpp
  src/playlist/Playlist.h
  src/playlist/Playlist.cpp
  src/playlist/PlaylistIo.h
  src/playlist/PlaylistIo.cpp
  src/playlist/TagLoader.h
  src/playlist/TagLoader.cpp
  src/settings/Settings.h
  src/settings/Settings.cpp
  src/ui/SettingsWindow.h
  src/ui/SettingsWindow.cpp
  src/net/Http.h
  src/net/Http.cpp
  src/net/SomaFm.h
  src/net/SomaFm.cpp
  src/radio/Station.h
  src/radio/Stations.h
  src/radio/RadioMenu.h
  src/radio/RadioMenu.cpp
  src/net/Json.h
  src/spotify/Text.h
  src/spotify/SpotifyAuth.h
  src/spotify/SpotifyAuth.cpp
  src/spotify/SpotifyApi.h
  src/spotify/SpotifyApi.cpp
  src/ui/SpotifySearchWindow.h
  src/ui/SpotifySearchWindow.cpp
  src/library/Utf.h
  src/library/LibraryDb.h
  src/library/LibraryDb.cpp
  src/library/Library.h
  src/library/Library.cpp
  src/ui/LibraryWindow.h
  src/ui/LibraryWindow.cpp
  src/gdrive/GoogleDrive.h
  src/gdrive/GoogleDrive.cpp
  src/gdrive/BuiltinClient.h
  src/gdrive/BuiltinClient.cpp
  src/ui/DriveBrowserWindow.h
  src/ui/DriveBrowserWindow.cpp
  resources/app.manifest
  resources/app.rc)

target_include_directories(wnamp PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_definitions(wnamp PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(wnamp PRIVATE wnamp_audio miniz sqlite3 user32 gdi32 ole32 windowscodecs comdlg32 shell32 uuid winhttp
                      ws2_32 bcrypt crypt32 comctl32 uxtheme shlwapi)
if(MSVC)
  target_compile_options(wnamp PRIVATE /W4 /utf-8 /permissive-)
endif()

# Ship the built-in default skin next to the exe (loaded when no other skin is given).
if(EXISTS "${CMAKE_SOURCE_DIR}/data/default.wsz")
  add_custom_command(TARGET wnamp POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:wnamp>/skins"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/data/default.wsz"
            "$<TARGET_FILE_DIR:wnamp>/skins/default.wsz")
endif()
