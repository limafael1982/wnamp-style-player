// Dependency-free unit tests for ui/MainMenu (the menu is built, never shown). Exit code 0 = all passed.
#include <windows.h>

#include <iostream>
#include <string>
#include <vector>

#include "ui/MainMenu.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            ++g_failures;                                                         \
            std::cout << "    FAIL " << __FILE__ << ":" << __LINE__ << ": " #cond "\n"; \
        }                                                                         \
    } while (0)

struct Item {
    std::wstring label;  // empty for a separator
    UINT id = 0;
    bool checked = false;
    bool submenu = false;
};

std::vector<Item> items(bool playlist, bool eq, bool top) {
    std::vector<Item> out;
    HMENU menu = mainmenu::build(playlist, eq, top);
    CHECK(menu != nullptr);
    if (!menu) return out;
    for (int i = 0; i < GetMenuItemCount(menu); ++i) {
        Item item;
        wchar_t text[128] = {};
        GetMenuStringW(menu, UINT(i), text, 128, MF_BYPOSITION);
        item.label = text;
        const UINT state = GetMenuState(menu, UINT(i), MF_BYPOSITION);
        if (!(state & MF_SEPARATOR)) item.id = GetMenuItemID(menu, i);
        item.checked = (state & MF_CHECKED) != 0;
        item.submenu = GetSubMenu(menu, i) != nullptr;
        out.push_back(item);
    }
    DestroyMenu(menu);
    return out;
}

void entriesAndOrder() {
    const std::vector<std::wstring> expected = {
        L"Settings...\tAlt+S", L"Play file...", L"Music library...\tAlt+L", L"Radio...", L"Spotify...",
        L"Google Drive...", L"Play stream URL from clipboard", L"", L"Playlist Editor\tAlt+E", L"Equalizer\tAlt+G",
        L"Always on top", L"", L"Exit"};
    const std::vector<Item> menu = items(false, false, false);
    CHECK(menu.size() == expected.size());
    for (size_t i = 0; i < menu.size() && i < expected.size(); ++i) CHECK(menu[i].label == expected[i]);
}

void spotifyIsATopLevelCommandNextToRadio() {
    const std::vector<Item> menu = items(false, false, false);
    int found = 0;
    for (size_t i = 0; i < menu.size(); ++i) {
        if (menu[i].id != mainmenu::kSpotify) continue;
        ++found;
        CHECK(menu[i].label == L"Spotify...");
        CHECK(!menu[i].submenu);
        CHECK(i > 0 && menu[i - 1].id == mainmenu::kRadio);
    }
    CHECK(found == 1);
}

void googleDriveIsATopLevelCommandAfterSpotify() {
    const std::vector<Item> menu = items(false, false, false);
    int found = 0;
    for (size_t i = 0; i < menu.size(); ++i) {
        if (menu[i].id != mainmenu::kGoogleDrive) continue;
        ++found;
        CHECK(menu[i].label == L"Google Drive...");
        CHECK(!menu[i].submenu);
        CHECK(!menu[i].checked);
        CHECK(i > 0 && menu[i - 1].id == mainmenu::kSpotify);
    }
    CHECK(found == 1);
}

void commandIdsAreUnique() {
    std::vector<UINT> ids;
    for (const Item& item : items(true, true, true))
        if (item.id) ids.push_back(item.id);
    for (size_t i = 0; i < ids.size(); ++i)
        for (size_t j = i + 1; j < ids.size(); ++j) CHECK(ids[i] != ids[j]);
}

void checkMarksFollowTheFlags() {
    for (int flags = 0; flags < 8; ++flags) {
        const bool playlist = (flags & 1) != 0, eq = (flags & 2) != 0, top = (flags & 4) != 0;
        for (const Item& item : items(playlist, eq, top)) {
            const bool expected = (item.id == mainmenu::kPlaylist && playlist) ||
                                  (item.id == mainmenu::kEq && eq) || (item.id == mainmenu::kTop && top);
            CHECK(item.checked == expected);
        }
    }
}

}  // namespace

int main() {
    const struct {
        const char* name;
        void (*run)();
    } tests[] = {
        {"entriesAndOrder", entriesAndOrder},
        {"spotifyIsATopLevelCommandNextToRadio", spotifyIsATopLevelCommandNextToRadio},
        {"googleDriveIsATopLevelCommandAfterSpotify", googleDriveIsATopLevelCommandAfterSpotify},
        {"commandIdsAreUnique", commandIdsAreUnique},
        {"checkMarksFollowTheFlags", checkMarksFollowTheFlags},
    };
    for (const auto& test : tests) {
        const int before = g_failures;
        test.run();
        std::cout << (g_failures == before ? "  [ OK ] " : "  [FAIL] ") << test.name << "\n";
    }
    return g_failures == 0 ? 0 : 1;
}
