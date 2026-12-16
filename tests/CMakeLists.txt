# Unit tests for the playlist model, playlist file I/O and the main menu's contents (no window is opened).
# Standalone on purpose: no GStreamer, no miniz, no network. Run with ..\runUT.ps1
cmake_minimum_required(VERSION 3.20)
project(wnamp_tests LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "This project targets native Windows (Win32) only.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(SRC ${CMAKE_CURRENT_SOURCE_DIR}/../src)

add_executable(wnamp_tests
  PlaylistIoTests.cpp
  ${SRC}/playlist/Playlist.cpp
  ${SRC}/playlist/PlaylistIo.cpp)
target_include_directories(wnamp_tests PRIVATE ${SRC})
target_compile_definitions(wnamp_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
if(MSVC)
  target_compile_options(wnamp_tests PRIVATE /W4 /utf-8 /permissive- /EHsc)
endif()

add_executable(main_menu_tests
  MainMenuTests.cpp
  ${SRC}/ui/MainMenu.cpp)
target_include_directories(main_menu_tests PRIVATE ${SRC})
target_compile_definitions(main_menu_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(main_menu_tests PRIVATE user32)
if(MSVC)
  target_compile_options(main_menu_tests PRIVATE /W4 /utf-8 /permissive- /EHsc)
endif()

add_executable(google_drive_tests
  GoogleDriveTests.cpp
  ${SRC}/gdrive/GoogleDrive.cpp)
target_include_directories(google_drive_tests PRIVATE ${SRC})
target_compile_definitions(google_drive_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(google_drive_tests PRIVATE winhttp ws2_32 bcrypt crypt32 shell32 ole32 shlwapi)
if(MSVC)
  target_compile_options(google_drive_tests PRIVATE /W4 /utf-8 /permissive- /EHsc)
endif()

enable_testing()
add_test(NAME main_menu_tests COMMAND main_menu_tests)
add_test(NAME google_drive_tests COMMAND google_drive_tests)
add_test(NAME wnamp_tests COMMAND wnamp_tests "${CMAKE_CURRENT_SOURCE_DIR}/data")
