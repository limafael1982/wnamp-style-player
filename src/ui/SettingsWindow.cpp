#include "ui/SettingsWindow.h"

#include <commdlg.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <memory>

#include "skin/Skin.h"
#include "ui/FolderPicker.h"

namespace {

constexpr wchar_t kClassName[] = L"WnampSettingsWindow";

constexpr int kIdSidebar = 1;
constexpr int kIdSkinList = 10;
constexpr int kIdSkinApplyBtn = 11;
constexpr int kIdSkinBrowseBtn = 12;
constexpr int kIdTrayCheck = 20;
constexpr int kIdBackgroundCheck = 21;
constexpr int kIdStationList = 30;
constexpr int kIdStationName = 31;
constexpr int kIdStationUrl = 32;
constexpr int kIdStationAdd = 33;
constexpr int kIdStationUpdate = 34;
constexpr int kIdStationRemove = 35;
constexpr int kIdSpotifyClientId = 40;
constexpr int kIdSpotifyRedirect = 41;
constexpr int kIdSpotifyConnect = 42;
constexpr int kIdSpotifyDisconnect = 43;
constexpr int kIdSpotifyPlaybackId = 44;
constexpr int kIdSpotifyPlaybackSecret = 45;
constexpr int kIdLibList = 50;
constexpr int kIdLibAdd = 51;
constexpr int kIdLibRemove = 52;
constexpr int kIdLibUpdate = 53;
constexpr int kIdLibFull = 54;
constexpr int kIdLibMonitor = 55;
constexpr int kIdLibStartup = 56;
constexpr int kIdDriveConnect = 62;
constexpr int kIdDriveDisconnect = 63;
constexpr UINT_PTR kLibStatusTimer = 1;

// main.bmp is 275px wide; titlebar.bmp's active strip starts at x=27 (see loadSkinPreview).
constexpr int kSkinMainW = 275;

enum class Page { Skin = 0, Behavior = 1, Radios = 2, Spotify = 3, Library = 4, GoogleDrive = 5 };

struct State {
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    UINT dpi = 96;
    SettingsWindow::Callbacks callbacks;
    Page page = Page::Skin;

    HWND sidebar = nullptr;

    // Skin page: a list of skins found via callbacks.getSkinDirs(), with a live preview of
    // the selected one (the skin's main.bmp plus its title bar strip) painted in WM_PAINT.
    HWND skinLabel = nullptr;
    HWND skinName = nullptr;
    HWND skinList = nullptr;
    HWND skinApplyBtn = nullptr;
    HWND skinBrowseBtn = nullptr;
    RECT skinPreviewRc{};
    std::vector<std::wstring> skinDirs;
    std::vector<SkinEntry> skinEntries;
    std::vector<uint32_t> previewPx;
    int previewW = 0, previewH = 0;
    std::wstring previewErr;

    // Behavior page.
    HWND trayCheck = nullptr;
    HWND backgroundCheck = nullptr;

    // Radios page.
    HWND stationList = nullptr;
    HWND stationNameLabel = nullptr;
    HWND stationNameEdit = nullptr;
    HWND stationUrlLabel = nullptr;
    HWND stationUrlEdit = nullptr;
    HWND stationAddBtn = nullptr;
    HWND stationUpdateBtn = nullptr;
    HWND stationRemoveBtn = nullptr;
    std::vector<radio::Station> stations;

    // Spotify page.
    HWND spotifyIdLabel = nullptr;
    HWND spotifyIdEdit = nullptr;
    HWND spotifyRedirectLabel = nullptr;
    HWND spotifyRedirectEdit = nullptr;  // read-only, so the URI can be selected and copied
    HWND spotifyHelp = nullptr;
    HWND spotifyConnectBtn = nullptr;
    HWND spotifyDisconnectBtn = nullptr;
    HWND spotifyStatus = nullptr;
    HWND spotifyPlaybackIdLabel = nullptr;
    HWND spotifyPlaybackIdEdit = nullptr;
    HWND spotifyPlaybackSecretLabel = nullptr;
    HWND spotifyPlaybackSecretEdit = nullptr;

    // Library page.
    HWND libLabel = nullptr;
    HWND libList = nullptr;
    HWND libAddBtn = nullptr;
    HWND libRemoveBtn = nullptr;
    HWND libUpdateBtn = nullptr;
    HWND libFullBtn = nullptr;
    HWND libMonitorCheck = nullptr;
    HWND libStartupCheck = nullptr;
    HWND libStatus = nullptr;
    std::vector<std::wstring> libDirs;

    // Google Drive page: just Connect / Disconnect; signing in happens in a small browser window.
    HWND driveIntro = nullptr;
    HWND driveConnectBtn = nullptr;
    HWND driveDisconnectBtn = nullptr;
    HWND driveStatus = nullptr;
    bool driveWaiting = false;  // a browser login is in progress
};

std::unique_ptr<State> g_state;

int scaled(const State& st, int value) { return MulDiv(value, static_cast<int>(st.dpi), 96); }

std::wstring lowerStr(std::wstring text) {
    for (auto& ch : text) ch = static_cast<wchar_t>(std::towlower(ch));
    return text;
}

void applyFont(State& st) {
    if (st.font) DeleteObject(st.font);
    st.font = CreateFontW(-MulDiv(9, static_cast<int>(st.dpi), 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    for (HWND h : {st.sidebar, st.skinLabel, st.skinName, st.skinList, st.skinApplyBtn, st.skinBrowseBtn, st.trayCheck,
                   st.backgroundCheck, st.stationList, st.stationNameLabel, st.stationNameEdit, st.stationUrlLabel,
                   st.stationUrlEdit, st.stationAddBtn, st.stationUpdateBtn, st.stationRemoveBtn,
                   st.spotifyIdLabel, st.spotifyIdEdit, st.spotifyRedirectLabel, st.spotifyRedirectEdit,
                   st.spotifyHelp, st.spotifyConnectBtn, st.spotifyDisconnectBtn, st.spotifyStatus,
                   st.spotifyPlaybackIdLabel, st.spotifyPlaybackIdEdit, st.spotifyPlaybackSecretLabel,
                   st.spotifyPlaybackSecretEdit, st.libLabel, st.libList, st.libAddBtn, st.libRemoveBtn,
                   st.libUpdateBtn, st.libFullBtn, st.libMonitorCheck, st.libStartupCheck, st.libStatus,
                   st.driveIntro, st.driveConnectBtn, st.driveDisconnectBtn, st.driveStatus})
        if (h) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(st.font), TRUE);
}

// Decodes the selected skin's main.bmp (with the titlebar's active strip composited on top,
// the same way the real main window draws it) into st.previewPx for paintSkinPreview().
void loadSkinPreview(State& st, int index) {
    st.previewPx.clear();
    st.previewW = st.previewH = 0;
    st.previewErr.clear();
    if (index < 0 || static_cast<size_t>(index) >= st.skinEntries.size()) return;

    Skin skin;
    std::wstring err;
    if (!skin.loadFromPath(st.skinEntries[static_cast<size_t>(index)].path, err)) {
        st.previewErr = err.empty() ? L"Cannot load this skin." : err;
        return;
    }
    const Image* main = skin.image(L"main");
    if (!main || !main->valid()) {
        st.previewErr = L"Skin has no main.bmp.";
        return;
    }
    st.previewW = main->w;
    st.previewH = main->h;
    st.previewPx = main->px;

    const Image* tb = skin.image(L"titlebar");
    if (tb && tb->valid()) {
        for (int y = 0; y < 14 && y < st.previewH && y < tb->h; ++y)
            for (int x = 0; x < kSkinMainW && x < st.previewW && x + 27 < tb->w; ++x)
                st.previewPx[size_t(y) * size_t(st.previewW) + size_t(x)] =
                    tb->px[size_t(y) * size_t(tb->w) + size_t(x + 27)];
    }
}

void updateSkinNameLabel(State& st) {
    if (!st.callbacks.currentSkinPath) return;
    const std::wstring path = st.callbacks.currentSkinPath();
    const size_t slash = path.find_last_of(L"\\/");
    SetWindowTextW(st.skinName, slash == std::wstring::npos ? path.c_str() : path.c_str() + slash + 1);
}

void refreshSkinList(State& st) {
    SendMessageW(st.skinList, LB_RESETCONTENT, 0, 0);
    st.skinEntries = listSkins(st.skinDirs);
    int sel = -1;
    const std::wstring cur = st.callbacks.currentSkinPath ? lowerStr(st.callbacks.currentSkinPath()) : L"";
    for (size_t i = 0; i < st.skinEntries.size(); ++i) {
        SendMessageW(st.skinList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(st.skinEntries[i].name.c_str()));
        if (!cur.empty() && lowerStr(st.skinEntries[i].path) == cur) sel = static_cast<int>(i);
    }
    if (sel < 0 && !st.skinEntries.empty()) sel = 0;
    if (sel >= 0) SendMessageW(st.skinList, LB_SETCURSEL, static_cast<WPARAM>(sel), 0);
    loadSkinPreview(st, sel);
}

void applySelectedSkin(State& st) {
    const int sel = static_cast<int>(SendMessageW(st.skinList, LB_GETCURSEL, 0, 0));
    if (sel < 0 || static_cast<size_t>(sel) >= st.skinEntries.size() || !st.callbacks.applySkin) return;
    st.callbacks.applySkin(st.skinEntries[static_cast<size_t>(sel)].path);
    updateSkinNameLabel(st);  // reflect the switch without disturbing the list's selection/scroll
}

// Lets the user pick a .wsz/.zip from anywhere on disk, copies it into the skins folder via
// callbacks.importSkin (so it persists and shows up here on future opens), and applies it.
void browseForSkin(State& st) {
    wchar_t buf[MAX_PATH * 2] = {};
    OPENFILENAMEW ofn{sizeof(ofn)};
    ofn.hwndOwner = st.hwnd;
    ofn.lpstrFilter = L"Winamp skins\0*.wsz;*.zip\0All files\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH * 2;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    if (!GetOpenFileNameW(&ofn) || !st.callbacks.importSkin) return;

    std::wstring err;
    if (!st.callbacks.importSkin(buf, err))
        MessageBoxW(st.hwnd, err.empty() ? L"Could not add this skin." : err.c_str(), L"Could not add skin",
                   MB_OK | MB_ICONWARNING);
    refreshSkinList(st);  // picks up the newly-copied file and selects it (it matches currentSkinPath now)
    InvalidateRect(st.hwnd, &st.skinPreviewRc, TRUE);
}

void refreshStationList(State& st) {
    SendMessageW(st.stationList, LB_RESETCONTENT, 0, 0);
    for (const auto& station : st.stations)
        SendMessageW(st.stationList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(station.title.c_str()));
}

void loadSelectedStation(State& st) {
    const int sel = static_cast<int>(SendMessageW(st.stationList, LB_GETCURSEL, 0, 0));
    if (sel < 0 || static_cast<size_t>(sel) >= st.stations.size()) return;
    SetWindowTextW(st.stationNameEdit, st.stations[static_cast<size_t>(sel)].title.c_str());
    SetWindowTextW(st.stationUrlEdit, st.stations[static_cast<size_t>(sel)].url.c_str());
}

void commitStations(State& st) {
    if (st.callbacks.setStations) st.callbacks.setStations(st.stations);
}

void refreshSpotifyStatus(State& st) {
    if (!st.spotifyStatus) return;
    const std::wstring text = st.callbacks.getSpotifyStatus ? st.callbacks.getSpotifyStatus() : std::wstring();
    SetWindowTextW(st.spotifyStatus, text.c_str());
}

void refreshDriveStatus(State& st) {
    if (!st.driveStatus) return;
    const std::wstring text =
        st.driveWaiting ? std::wstring(L"Waiting for you to choose your Google account in the sign-in window... "
                                       L"(Disconnect cancels)")
                        : (st.callbacks.getDriveStatus ? st.callbacks.getDriveStatus() : std::wstring());
    SetWindowTextW(st.driveStatus, text.c_str());
    EnableWindow(st.driveConnectBtn, !st.driveWaiting);
}

void refreshLibraryStatus(State& st) {
    if (!st.libStatus) return;
    const std::wstring text = st.callbacks.getLibraryStatus ? st.callbacks.getLibraryStatus() : std::wstring();
    SetWindowTextW(st.libStatus, text.c_str());
}

void refreshLibraryList(State& st) {
    SendMessageW(st.libList, LB_RESETCONTENT, 0, 0);
    for (const std::wstring& dir : st.libDirs)
        SendMessageW(st.libList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(dir.c_str()));
    EnableWindow(st.libRemoveBtn, !st.libDirs.empty());
    EnableWindow(st.libUpdateBtn, !st.libDirs.empty());
    EnableWindow(st.libFullBtn, !st.libDirs.empty());
}

void commitLibraryDirs(State& st) {
    if (st.callbacks.setLibraryDirs) st.callbacks.setLibraryDirs(st.libDirs);
    refreshLibraryStatus(st);
}

bool sameFolder(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()), TRUE) ==
           CSTR_EQUAL;
}

void loadFromCallbacks(State& st) {
    updateSkinNameLabel(st);
    if (st.spotifyIdEdit) {
        if (st.callbacks.getSpotifyClientId) SetWindowTextW(st.spotifyIdEdit, st.callbacks.getSpotifyClientId().c_str());
        if (st.callbacks.getSpotifyRedirectUri)
            SetWindowTextW(st.spotifyRedirectEdit, st.callbacks.getSpotifyRedirectUri().c_str());
        if (st.callbacks.getSpotifyPlaybackClientId && st.spotifyPlaybackIdEdit)
            SetWindowTextW(st.spotifyPlaybackIdEdit, st.callbacks.getSpotifyPlaybackClientId().c_str());
        if (st.callbacks.getSpotifyPlaybackClientSecret && st.spotifyPlaybackSecretEdit)
            SetWindowTextW(st.spotifyPlaybackSecretEdit, st.callbacks.getSpotifyPlaybackClientSecret().c_str());
        refreshSpotifyStatus(st);
    }
    if (st.callbacks.getSkinDirs) st.skinDirs = st.callbacks.getSkinDirs();
    if (st.skinList) refreshSkinList(st);
    if (st.callbacks.getShowTrayIcon)
        SendMessageW(st.trayCheck, BM_SETCHECK, st.callbacks.getShowTrayIcon() ? BST_CHECKED : BST_UNCHECKED, 0);
    if (st.callbacks.getKeepRunningInBackground)
        SendMessageW(st.backgroundCheck, BM_SETCHECK,
                     st.callbacks.getKeepRunningInBackground() ? BST_CHECKED : BST_UNCHECKED, 0);
    if (st.callbacks.getStations) {
        st.stations = st.callbacks.getStations();
        refreshStationList(st);
    }
    SetWindowTextW(st.stationNameEdit, L"");
    SetWindowTextW(st.stationUrlEdit, L"");
    if (st.callbacks.getLibraryDirs) st.libDirs = st.callbacks.getLibraryDirs();
    refreshLibraryList(st);
    if (st.callbacks.getLibraryMonitor)
        SendMessageW(st.libMonitorCheck, BM_SETCHECK, st.callbacks.getLibraryMonitor() ? BST_CHECKED : BST_UNCHECKED, 0);
    if (st.callbacks.getLibraryScanOnStartup)
        SendMessageW(st.libStartupCheck, BM_SETCHECK,
                     st.callbacks.getLibraryScanOnStartup() ? BST_CHECKED : BST_UNCHECKED, 0);
    refreshLibraryStatus(st);
    refreshDriveStatus(st);
}

void showPage(State& st, Page page) {
    st.page = page;
    const int show[6] = {page == Page::Skin, page == Page::Behavior, page == Page::Radios, page == Page::Spotify,
                         page == Page::Library, page == Page::GoogleDrive};
    for (HWND h : {st.skinLabel, st.skinName, st.skinList, st.skinApplyBtn, st.skinBrowseBtn})
        ShowWindow(h, show[0] ? SW_SHOW : SW_HIDE);
    for (HWND h : {st.trayCheck, st.backgroundCheck}) ShowWindow(h, show[1] ? SW_SHOW : SW_HIDE);
    for (HWND h : {st.stationList, st.stationNameLabel, st.stationNameEdit, st.stationUrlLabel, st.stationUrlEdit,
                   st.stationAddBtn, st.stationUpdateBtn, st.stationRemoveBtn})
        ShowWindow(h, show[2] ? SW_SHOW : SW_HIDE);
    for (HWND h : {st.spotifyIdLabel, st.spotifyIdEdit, st.spotifyRedirectLabel, st.spotifyRedirectEdit,
                   st.spotifyHelp, st.spotifyConnectBtn, st.spotifyDisconnectBtn, st.spotifyStatus,
                   st.spotifyPlaybackIdLabel, st.spotifyPlaybackIdEdit, st.spotifyPlaybackSecretLabel,
                   st.spotifyPlaybackSecretEdit})
        ShowWindow(h, show[3] ? SW_SHOW : SW_HIDE);
    for (HWND h : {st.libLabel, st.libList, st.libAddBtn, st.libRemoveBtn, st.libUpdateBtn, st.libFullBtn,
                   st.libMonitorCheck, st.libStartupCheck, st.libStatus})
        ShowWindow(h, show[4] ? SW_SHOW : SW_HIDE);
    for (HWND h : {st.driveIntro, st.driveConnectBtn, st.driveDisconnectBtn, st.driveStatus})
        ShowWindow(h, show[5] ? SW_SHOW : SW_HIDE);
    if (page == Page::Library) refreshLibraryStatus(st);
    InvalidateRect(st.hwnd, nullptr, TRUE);  // the preview panel is custom-painted, not a child window
}

HWND makeStatic(HWND parent, HINSTANCE hi, const wchar_t* text, int x, int y, int w, int h, DWORD extraStyle = 0) {
    return CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | extraStyle, x, y, w, h, parent, nullptr, hi,
                           nullptr);
}

HWND makeEdit(HWND parent, HINSTANCE hi, int id, int x, int y, int w, int h) {
    return CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, x, y, w, h, parent,
                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hi, nullptr);
}

HWND makeButton(HWND parent, HINSTANCE hi, int id, const wchar_t* text, int x, int y, int w, int h,
               DWORD extraStyle = BS_PUSHBUTTON) {
    return CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | extraStyle, x, y, w, h, parent,
                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hi, nullptr);
}

// Small line-art glyphs for the sidebar, drawn with GDI rather than borrowed from any
// icon set, so there is no asset or license to track: a picture frame for Skin, a gear
// for Behavior, a little radio for Radios.
void drawCategoryIcon(HDC dc, int cx, int cy, int size, Page page, COLORREF color) {
    const int half = size / 2;
    HPEN pen = CreatePen(PS_SOLID, std::max(1, size / 12), color);
    HPEN oldPen = static_cast<HPEN>(SelectObject(dc, pen));
    HBRUSH oldBrush = static_cast<HBRUSH>(SelectObject(dc, GetStockObject(NULL_BRUSH)));
    switch (page) {
        case Page::Skin: {
            RoundRect(dc, cx - half, cy - half, cx + half, cy + half, size / 6, size / 6);
            Ellipse(dc, cx - half + size / 6, cy - half + size / 6, cx - half + size / 3, cy - half + size / 3);
            const POINT mountain[3] = {{cx - half + size / 8, cy + half - size / 8},
                                       {cx - size / 10, cy - size / 8},
                                       {cx + half - size / 8, cy + half - size / 8}};
            HBRUSH fill = CreateSolidBrush(color);
            HBRUSH oldFill = static_cast<HBRUSH>(SelectObject(dc, fill));
            Polygon(dc, mountain, 3);
            SelectObject(dc, oldFill);
            DeleteObject(fill);
            break;
        }
        case Page::Behavior: {
            const int r = half - size / 8;
            Ellipse(dc, cx - r, cy - r, cx + r, cy + r);
            const int toothLen = size / 6;
            for (int i = 0; i < 8; ++i) {
                const double angle = i * (3.14159265358979323846 * 2.0 / 8.0);
                const int x0 = cx + static_cast<int>(r * std::cos(angle));
                const int y0 = cy + static_cast<int>(r * std::sin(angle));
                const int x1 = cx + static_cast<int>((r + toothLen) * std::cos(angle));
                const int y1 = cy + static_cast<int>((r + toothLen) * std::sin(angle));
                MoveToEx(dc, x0, y0, nullptr);
                LineTo(dc, x1, y1);
            }
            const int holeR = r / 2;
            Ellipse(dc, cx - holeR, cy - holeR, cx + holeR, cy + holeR);
            break;
        }
        case Page::Radios: {
            RoundRect(dc, cx - half, cy - half / 2, cx + half, cy + half, size / 8, size / 8);
            MoveToEx(dc, cx + half / 2, cy - half / 2, nullptr);
            LineTo(dc, cx + half, cy - half - size / 6);
            const int knobR = std::max(1, size / 7);
            Ellipse(dc, cx - half / 2 - knobR, cy - knobR, cx - half / 2 + knobR, cy + knobR);
            Ellipse(dc, cx + half / 2 - 2 * knobR, cy - knobR, cx + half / 2, cy + knobR);
            break;
        }
        case Page::Library: {  // a folder
            RoundRect(dc, cx - half, cy - half / 2, cx + half, cy + half - size / 8, size / 8, size / 8);
            const POINT tab[4] = {{cx - half, cy - half / 2},
                                  {cx - half, cy - half + size / 10},
                                  {cx - half / 5, cy - half + size / 10},
                                  {cx, cy - half / 2}};
            Polyline(dc, tab, 4);
            break;
        }
        case Page::GoogleDrive: {  // a generic cloud (not any service's logo)
            // The union of two bumps and a flat base, outlined once.
            const int base = cy + half / 2;
            const int bumpSmall = size * 2 / 5, bumpBig = size * 3 / 5;
            HRGN cloud = CreateRoundRectRgn(cx - half, base - bumpSmall, cx + half + 1, base + 1, bumpSmall, bumpSmall);
            HRGN left = CreateEllipticRgn(cx - half + size / 8, base - bumpSmall - size / 6, cx - half + size / 8 + bumpSmall,
                                          base - size / 6 + 1);
            HRGN right = CreateEllipticRgn(cx - size / 10, base - bumpBig - size / 10, cx - size / 10 + bumpBig, base - size / 10);
            CombineRgn(cloud, cloud, left, RGN_OR);
            CombineRgn(cloud, cloud, right, RGN_OR);
            HBRUSH outline = CreateSolidBrush(color);
            const int thick = std::max(1, size / 12);
            FrameRgn(dc, cloud, outline, thick, thick);
            DeleteObject(outline);
            DeleteObject(right);
            DeleteObject(left);
            DeleteObject(cloud);
            break;
        }
        case Page::Spotify: {  // a generic music note (not any service's logo)
            const int headR = std::max(2, size / 6);
            const int stemX = cx + size / 8;
            Ellipse(dc, stemX - 2 * headR, cy + half / 2 - headR, stemX, cy + half / 2 + headR);
            MoveToEx(dc, stemX, cy + half / 2, nullptr);
            LineTo(dc, stemX, cy - half);
            LineTo(dc, stemX + size / 4, cy - half + size / 5);
            break;
        }
    }
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

// Draws the selected skin's preview (or an error/empty-state message) into st.skinPreviewRc.
// Mirrors SkinBrowser's own preview painter: nearest-neighbour integer upscale, cropped to
// the panel if it's smaller than the skin's 275px width.
void paintSkinPreview(State& st, HDC dc) {
    const RECT& r = st.skinPreviewRc;
    HBRUSH bg = CreateSolidBrush(RGB(32, 32, 32));
    FillRect(dc, &r, bg);
    DeleteObject(bg);

    const int areaW = r.right - r.left, areaH = r.bottom - r.top;
    if (st.previewPx.empty() || st.previewW <= 0 || st.previewH <= 0) {
        std::wstring msg = st.previewErr;
        if (msg.empty()) {
            msg = L"No skins found.\nPut .wsz files or unpacked skin folders in:\n";
            for (const auto& dir : st.skinDirs) msg += L"\n" + dir;
        }
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(220, 220, 220));
        HGDIOBJ old = SelectObject(dc, st.font);
        RECT t = r;
        InflateRect(&t, -scaled(st, 8), -scaled(st, 8));
        DrawTextW(dc, msg.c_str(), -1, &t, DT_CENTER | DT_VCENTER | DT_WORDBREAK | DT_NOPREFIX);
        SelectObject(dc, old);
        return;
    }

    const int scale = std::max(1, std::min(areaW / st.previewW, areaH / st.previewH));
    const int w = st.previewW * scale, h = st.previewH * scale;
    const int x = r.left + (areaW - w) / 2, y = r.top + (areaH - h) / 2;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = st.previewW;
    bi.bmiHeader.biHeight = -st.previewH;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    const int oldMode = SetStretchBltMode(dc, COLORONCOLOR);  // nearest neighbour
    IntersectClipRect(dc, r.left, r.top, r.right, r.bottom);
    StretchDIBits(dc, x, y, w, h, 0, 0, st.previewW, st.previewH, st.previewPx.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
    SetStretchBltMode(dc, oldMode);
}

void buildControls(State& st, HWND h, HINSTANCE hi) {
    const int pageX = scaled(st, 150), pageW = scaled(st, 450);

    st.sidebar = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT |
                                     LBS_OWNERDRAWFIXED | LBS_HASSTRINGS,
                                 scaled(st, 10), scaled(st, 10), scaled(st, 128), scaled(st, 410), h,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSidebar)), hi, nullptr);
    for (const wchar_t* name : {L"Skin", L"Behavior", L"Radios", L"Spotify", L"Library", L"Google Drive"})
        SendMessageW(st.sidebar, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
    SendMessageW(st.sidebar, LB_SETCURSEL, 0, 0);

    // Skin page: "Current skin" label, then a list of skins on the left of the page with a
    // live preview of the selected one on the right.
    st.skinLabel = makeStatic(h, hi, L"Current skin:", pageX, scaled(st, 14), pageW, scaled(st, 18));
    st.skinName = makeStatic(h, hi, L"", pageX, scaled(st, 34), pageW, scaled(st, 18));
    const int skinListW = scaled(st, 150), skinListY = scaled(st, 60), skinListH = scaled(st, 330);
    st.skinList = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                                  WS_CHILD | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, pageX,
                                  skinListY, skinListW, skinListH, h,
                                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSkinList)), hi, nullptr);
    st.skinPreviewRc = RECT{pageX + skinListW + scaled(st, 10), skinListY, pageX + pageW, skinListY + skinListH};
    st.skinBrowseBtn = makeButton(h, hi, kIdSkinBrowseBtn, L"Browse...", pageX, skinListY + skinListH + scaled(st, 10),
                                 skinListW, scaled(st, 26));
    st.skinApplyBtn = makeButton(h, hi, kIdSkinApplyBtn, L"Use this skin", st.skinPreviewRc.left,
                                 skinListY + skinListH + scaled(st, 10), scaled(st, 150), scaled(st, 26));

    // Behavior page.
    st.trayCheck = makeButton(h, hi, kIdTrayCheck, L"Show system tray icon", pageX, scaled(st, 14), pageW,
                             scaled(st, 20), BS_AUTOCHECKBOX);
    st.backgroundCheck =
        makeButton(h, hi, kIdBackgroundCheck, L"Keep running in the background when the window is closed", pageX,
                  scaled(st, 42), pageW, scaled(st, 40), BS_AUTOCHECKBOX | BS_MULTILINE);

    // Radios page.
    st.stationList = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                                     WS_CHILD | WS_TABSTOP | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL,
                                     pageX, scaled(st, 14), pageW, scaled(st, 140), h,
                                     reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdStationList)), hi, nullptr);
    st.stationNameLabel = makeStatic(h, hi, L"Name:", pageX, scaled(st, 162), pageW, scaled(st, 16));
    st.stationNameEdit = makeEdit(h, hi, kIdStationName, pageX, scaled(st, 180), pageW, scaled(st, 22));
    st.stationUrlLabel = makeStatic(h, hi, L"URL:", pageX, scaled(st, 208), pageW, scaled(st, 16));
    st.stationUrlEdit = makeEdit(h, hi, kIdStationUrl, pageX, scaled(st, 226), pageW, scaled(st, 22));
    const int btnW = scaled(st, 104), btnY = scaled(st, 256);
    st.stationAddBtn = makeButton(h, hi, kIdStationAdd, L"Add", pageX, btnY, btnW, scaled(st, 26));
    st.stationUpdateBtn = makeButton(h, hi, kIdStationUpdate, L"Update", pageX + btnW + scaled(st, 8), btnY, btnW,
                                     scaled(st, 26));
    st.stationRemoveBtn = makeButton(h, hi, kIdStationRemove, L"Remove", pageX + 2 * (btnW + scaled(st, 8)), btnY,
                                     btnW, scaled(st, 26));

    // Spotify page.
    st.spotifyIdLabel = makeStatic(h, hi, L"Spotify Client ID:", pageX, scaled(st, 14), pageW, scaled(st, 16));
    st.spotifyIdEdit = makeEdit(h, hi, kIdSpotifyClientId, pageX, scaled(st, 32), pageW, scaled(st, 22));
    st.spotifyRedirectLabel =
        makeStatic(h, hi, L"Redirect URI to register in your Spotify app:", pageX, scaled(st, 66), pageW, scaled(st, 16));
    st.spotifyRedirectEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                             WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL | ES_READONLY, pageX,
                                             scaled(st, 84), pageW, scaled(st, 22), h,
                                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSpotifyRedirect)), hi,
                                             nullptr);
    st.spotifyPlaybackIdLabel =
        makeStatic(h, hi, L"Playback Client ID (optional):", pageX, scaled(st, 112), pageW, scaled(st, 16));
    st.spotifyPlaybackIdEdit = makeEdit(h, hi, kIdSpotifyPlaybackId, pageX, scaled(st, 130), pageW, scaled(st, 22));
    st.spotifyPlaybackSecretLabel =
        makeStatic(h, hi, L"Playback Client Secret (only if that app has one):", pageX, scaled(st, 160), pageW,
                   scaled(st, 16));
    st.spotifyPlaybackSecretEdit =
        makeEdit(h, hi, kIdSpotifyPlaybackSecret, pageX, scaled(st, 178), pageW, scaled(st, 22));
    st.spotifyHelp = makeStatic(
        h, hi,
        L"One-time setup (needs a Spotify Premium account):\r\n"
        L"1. Open developer.spotify.com/dashboard and create an app.\r\n"
        L"2. Add the Redirect URI above to the app, then add your own Spotify account under User Management.\r\n"
        L"3. Paste the app's Client ID here and click Connect. Your browser opens so you can approve access.\r\n\r\n"
        L"Wnamp never sees your Spotify password: the login happens on spotify.com, and only an "
        L"encrypted access token is kept on this PC.",
        pageX, scaled(st, 206), pageW, scaled(st, 96));
    st.spotifyConnectBtn = makeButton(h, hi, kIdSpotifyConnect, L"Connect to Spotify", pageX, scaled(st, 306),
                                      scaled(st, 150), scaled(st, 26));
    st.spotifyDisconnectBtn = makeButton(h, hi, kIdSpotifyDisconnect, L"Disconnect", pageX + scaled(st, 160),
                                         scaled(st, 306), scaled(st, 110), scaled(st, 26));
    st.spotifyStatus = makeStatic(h, hi, L"", pageX, scaled(st, 342), pageW, scaled(st, 36));

    // Library page: the music folders, update buttons and the monitoring options.
    st.libLabel = makeStatic(h, hi, L"Folders Wnamp searches for songs (including their subfolders):", pageX,
                             scaled(st, 14), pageW, scaled(st, 18));
    st.libList = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                                 WS_CHILD | WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                                 pageX, scaled(st, 36), pageW, scaled(st, 176), h,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdLibList)), hi, nullptr);
    const int libBtnW = scaled(st, 140), libGap = scaled(st, 8);
    st.libAddBtn = makeButton(h, hi, kIdLibAdd, L"Add folder...", pageX, scaled(st, 222), libBtnW, scaled(st, 26));
    st.libRemoveBtn = makeButton(h, hi, kIdLibRemove, L"Remove folder", pageX + libBtnW + libGap, scaled(st, 222),
                                 libBtnW, scaled(st, 26));
    st.libUpdateBtn = makeButton(h, hi, kIdLibUpdate, L"Update library now", pageX, scaled(st, 258), libBtnW,
                                 scaled(st, 26));
    st.libFullBtn = makeButton(h, hi, kIdLibFull, L"Full rescan", pageX + libBtnW + libGap, scaled(st, 258), libBtnW,
                               scaled(st, 26));
    st.libMonitorCheck = makeButton(h, hi, kIdLibMonitor, L"Monitor the folders and update the library automatically when files change",
                                    pageX, scaled(st, 302), pageW, scaled(st, 36), BS_AUTOCHECKBOX | BS_MULTILINE);
    st.libStartupCheck = makeButton(h, hi, kIdLibStartup, L"Scan the folders when Wnamp starts", pageX,
                                    scaled(st, 342), pageW, scaled(st, 20), BS_AUTOCHECKBOX);
    st.libStatus = makeStatic(h, hi, L"", pageX, scaled(st, 374), pageW, scaled(st, 36));

    // Google Drive page.
    st.driveIntro = makeStatic(
        h, hi,
        L"Play the music in your Google Drive. Click Connect and choose your Google account in the small "
        L"window that opens.\r\n\r\n"
        L"Wnamp only reads your files and never changes them, and it never sees your password. Songs "
        L"downloaded to play are deleted when the player closes.",
        pageX, scaled(st, 14), pageW, scaled(st, 92));
    st.driveConnectBtn = makeButton(h, hi, kIdDriveConnect, L"Connect to Google Drive", pageX, scaled(st, 112),
                                    scaled(st, 170), scaled(st, 26));
    st.driveDisconnectBtn = makeButton(h, hi, kIdDriveDisconnect, L"Disconnect", pageX + scaled(st, 180),
                                       scaled(st, 112), scaled(st, 110), scaled(st, 26));
    st.driveStatus = makeStatic(h, hi, L"", pageX, scaled(st, 146), pageW, scaled(st, 52));

    applyFont(st);
    showPage(st, Page::Skin);  // sets the correct WS_VISIBLE state for every control above
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    State* st = g_state.get();
    switch (m) {
        case WM_CREATE: {
            if (!st) return -1;
            st->hwnd = h;
            st->dpi = GetDpiForWindow(h);
            const HINSTANCE hi = reinterpret_cast<const CREATESTRUCTW*>(l)->hInstance;
            buildControls(*st, h, hi);
            loadFromCallbacks(*st);
            SetTimer(h, kLibStatusTimer, 1000, nullptr);  // keeps the library status line fresh while scanning
            return 0;
        }
        case WM_TIMER:
            if (st && w == kLibStatusTimer && st->page == Page::Library) refreshLibraryStatus(*st);
            return 0;
        case WM_COMMAND: {
            if (!st) break;
            const int id = LOWORD(w), code = HIWORD(w);
            if (id == kIdSidebar && code == LBN_SELCHANGE) {
                const int sel = static_cast<int>(SendMessageW(st->sidebar, LB_GETCURSEL, 0, 0));
                if (sel >= 0) showPage(*st, static_cast<Page>(sel));
            } else if (id == kIdSkinList && code == LBN_SELCHANGE) {
                loadSkinPreview(*st, static_cast<int>(SendMessageW(st->skinList, LB_GETCURSEL, 0, 0)));
                InvalidateRect(h, &st->skinPreviewRc, TRUE);
            } else if (id == kIdSkinList && code == LBN_DBLCLK) {
                applySelectedSkin(*st);
            } else if (id == kIdSkinApplyBtn && code == BN_CLICKED) {
                applySelectedSkin(*st);
            } else if (id == kIdSkinBrowseBtn && code == BN_CLICKED) {
                browseForSkin(*st);
            } else if (id == kIdTrayCheck && code == BN_CLICKED) {
                const bool checked = SendMessageW(st->trayCheck, BM_GETCHECK, 0, 0) == BST_CHECKED;
                if (st->callbacks.setShowTrayIcon) st->callbacks.setShowTrayIcon(checked);
            } else if (id == kIdBackgroundCheck && code == BN_CLICKED) {
                const bool checked = SendMessageW(st->backgroundCheck, BM_GETCHECK, 0, 0) == BST_CHECKED;
                if (st->callbacks.setKeepRunningInBackground) st->callbacks.setKeepRunningInBackground(checked);
            } else if (id == kIdSpotifyConnect && code == BN_CLICKED) {
                wchar_t buf[256] = {};
                GetWindowTextW(st->spotifyIdEdit, buf, 256);
                std::wstring clientId;
                for (const wchar_t* p = buf; *p; ++p)
                    if (!std::iswspace(*p)) clientId += *p;
                const bool looksValid =
                    clientId.size() == 32 && std::all_of(clientId.begin(), clientId.end(), [](wchar_t c) {
                        return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
                    });
                if (!looksValid) {
                    MessageBoxW(h, L"Paste the Client ID of your Spotify app (32 letters and digits) first.",
                                L"Spotify", MB_OK | MB_ICONINFORMATION);
                } else if (st->callbacks.connectSpotify) {
                    if (st->callbacks.setSpotifyClientId) st->callbacks.setSpotifyClientId(clientId);
                    wchar_t pbuf[512];
                    if (st->spotifyPlaybackIdEdit && st->callbacks.setSpotifyPlaybackClientId) {
                        GetWindowTextW(st->spotifyPlaybackIdEdit, pbuf, 512);
                        std::wstring pid;
                        for (const wchar_t* p = pbuf; *p; ++p)
                            if (!std::iswspace(*p)) pid += *p;
                        st->callbacks.setSpotifyPlaybackClientId(pid);
                    }
                    if (st->spotifyPlaybackSecretEdit && st->callbacks.setSpotifyPlaybackClientSecret) {
                        GetWindowTextW(st->spotifyPlaybackSecretEdit, pbuf, 512);
                        st->callbacks.setSpotifyPlaybackClientSecret(pbuf);
                    }
                    EnableWindow(st->spotifyConnectBtn, FALSE);
                    SetWindowTextW(st->spotifyStatus, L"Waiting for you to approve access in the browser...");
                    st->callbacks.connectSpotify([](const std::wstring& message) {
                        State* cur = g_state.get();  // the window may have been closed meanwhile
                        if (!cur || !cur->hwnd || !IsWindow(cur->hwnd)) return;
                        EnableWindow(cur->spotifyConnectBtn, TRUE);
                        refreshSpotifyStatus(*cur);
                        if (!message.empty())
                            MessageBoxW(cur->hwnd, message.c_str(), L"Spotify", MB_OK | MB_ICONWARNING);
                    });
                }
            } else if (id == kIdSpotifyDisconnect && code == BN_CLICKED) {
                if (st->callbacks.disconnectSpotify) st->callbacks.disconnectSpotify();
                refreshSpotifyStatus(*st);
            } else if (id == kIdDriveConnect && code == BN_CLICKED) {
                if (st->callbacks.connectDrive) {
                    st->driveWaiting = true;
                    refreshDriveStatus(*st);
                    st->callbacks.connectDrive([](const std::wstring& message) {
                        State* cur = g_state.get();  // the window may have been closed meanwhile
                        if (!cur || !cur->hwnd || !IsWindow(cur->hwnd)) return;
                        cur->driveWaiting = false;
                        refreshDriveStatus(*cur);
                        if (!message.empty())
                            MessageBoxW(cur->hwnd, message.c_str(), L"Google Drive", MB_OK | MB_ICONWARNING);
                    });
                }
            } else if (id == kIdDriveDisconnect && code == BN_CLICKED) {
                if (st->driveWaiting) {
                    if (st->callbacks.cancelDriveLogin) st->callbacks.cancelDriveLogin();  // done() resets the state
                } else {
                    if (st->callbacks.disconnectDrive) st->callbacks.disconnectDrive();
                    refreshDriveStatus(*st);
                }
            } else if (id == kIdLibAdd && code == BN_CLICKED) {
                const std::wstring dir = pickFolderDialog(h, L"Add a music folder to the library");
                if (!dir.empty() &&
                    std::none_of(st->libDirs.begin(), st->libDirs.end(),
                                 [&](const std::wstring& d) { return sameFolder(d, dir); })) {
                    st->libDirs.push_back(dir);
                    refreshLibraryList(*st);
                    commitLibraryDirs(*st);
                }
            } else if (id == kIdLibRemove && code == BN_CLICKED) {
                const int sel = static_cast<int>(SendMessageW(st->libList, LB_GETCURSEL, 0, 0));
                if (sel >= 0 && static_cast<size_t>(sel) < st->libDirs.size()) {
                    st->libDirs.erase(st->libDirs.begin() + sel);
                    refreshLibraryList(*st);
                    commitLibraryDirs(*st);
                }
            } else if ((id == kIdLibUpdate || id == kIdLibFull) && code == BN_CLICKED) {
                if (st->callbacks.rescanLibrary) st->callbacks.rescanLibrary(id == kIdLibFull);
                refreshLibraryStatus(*st);
            } else if (id == kIdLibMonitor && code == BN_CLICKED) {
                const bool checked = SendMessageW(st->libMonitorCheck, BM_GETCHECK, 0, 0) == BST_CHECKED;
                if (st->callbacks.setLibraryMonitor) st->callbacks.setLibraryMonitor(checked);
            } else if (id == kIdLibStartup && code == BN_CLICKED) {
                const bool checked = SendMessageW(st->libStartupCheck, BM_GETCHECK, 0, 0) == BST_CHECKED;
                if (st->callbacks.setLibraryScanOnStartup) st->callbacks.setLibraryScanOnStartup(checked);
            } else if (id == kIdStationList && code == LBN_SELCHANGE) {
                loadSelectedStation(*st);
            } else if (id == kIdStationAdd && code == BN_CLICKED) {
                wchar_t nameBuf[256] = {}, urlBuf[2048] = {};
                GetWindowTextW(st->stationNameEdit, nameBuf, 256);
                GetWindowTextW(st->stationUrlEdit, urlBuf, 2048);
                if (nameBuf[0] && urlBuf[0]) {
                    st->stations.push_back(radio::Station{nameBuf, urlBuf});
                    commitStations(*st);
                    refreshStationList(*st);
                    SendMessageW(st->stationList, LB_SETCURSEL, static_cast<WPARAM>(st->stations.size() - 1), 0);
                }
            } else if (id == kIdStationUpdate && code == BN_CLICKED) {
                const int sel = static_cast<int>(SendMessageW(st->stationList, LB_GETCURSEL, 0, 0));
                if (sel >= 0 && static_cast<size_t>(sel) < st->stations.size()) {
                    wchar_t nameBuf[256] = {}, urlBuf[2048] = {};
                    GetWindowTextW(st->stationNameEdit, nameBuf, 256);
                    GetWindowTextW(st->stationUrlEdit, urlBuf, 2048);
                    if (nameBuf[0] && urlBuf[0]) {
                        st->stations[static_cast<size_t>(sel)] = radio::Station{nameBuf, urlBuf};
                        commitStations(*st);
                        refreshStationList(*st);
                        SendMessageW(st->stationList, LB_SETCURSEL, static_cast<WPARAM>(sel), 0);
                    }
                }
            } else if (id == kIdStationRemove && code == BN_CLICKED) {
                const int sel = static_cast<int>(SendMessageW(st->stationList, LB_GETCURSEL, 0, 0));
                if (sel >= 0 && static_cast<size_t>(sel) < st->stations.size()) {
                    st->stations.erase(st->stations.begin() + sel);
                    commitStations(*st);
                    refreshStationList(*st);
                    SetWindowTextW(st->stationNameEdit, L"");
                    SetWindowTextW(st->stationUrlEdit, L"");
                }
            }
            return 0;
        }
        case WM_MEASUREITEM: {
            if (!st) break;
            auto* mis = reinterpret_cast<MEASUREITEMSTRUCT*>(l);
            if (mis->CtlID == static_cast<UINT>(kIdSidebar)) mis->itemHeight = static_cast<UINT>(scaled(*st, 30));
            return TRUE;
        }
        case WM_DRAWITEM: {
            if (!st) break;
            auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(l);
            if (dis->CtlID != static_cast<UINT>(kIdSidebar)) break;
            const bool selected = (dis->itemState & ODS_SELECTED) != 0;
            const COLORREF bg = selected ? GetSysColor(COLOR_HIGHLIGHT) : GetSysColor(COLOR_WINDOW);
            const COLORREF fg = selected ? GetSysColor(COLOR_HIGHLIGHTTEXT) : GetSysColor(COLOR_WINDOWTEXT);
            HBRUSH bgBrush = CreateSolidBrush(bg);
            FillRect(dis->hDC, &dis->rcItem, bgBrush);
            DeleteObject(bgBrush);
            if (dis->itemID != static_cast<UINT>(-1)) {
                const int iconSize = scaled(*st, 18);
                const int pad = scaled(*st, 8);
                const int cy = (dis->rcItem.top + dis->rcItem.bottom) / 2;
                const int cx = dis->rcItem.left + pad + iconSize / 2;
                drawCategoryIcon(dis->hDC, cx, cy, iconSize, static_cast<Page>(dis->itemID), fg);

                wchar_t text[64] = {};
                SendMessageW(dis->hwndItem, LB_GETTEXT, dis->itemID, reinterpret_cast<LPARAM>(text));
                RECT textRc = dis->rcItem;
                textRc.left += pad * 2 + iconSize;
                SetBkMode(dis->hDC, TRANSPARENT);
                SetTextColor(dis->hDC, fg);
                HFONT oldFont = static_cast<HFONT>(SelectObject(dis->hDC, st->font));
                DrawTextW(dis->hDC, text, -1, &textRc, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
                SelectObject(dis->hDC, oldFont);
            }
            if (dis->itemState & ODS_FOCUS) DrawFocusRect(dis->hDC, &dis->rcItem);
            return TRUE;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            if (st && st->page == Page::Skin) paintSkinPreview(*st, dc);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_DPICHANGED: {
            if (!st) break;
            st->dpi = HIWORD(w);
            const RECT* r = reinterpret_cast<const RECT*>(l);
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                        SWP_NOZORDER | SWP_NOACTIVATE);
            applyFont(*st);
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(h);
            return 0;
        case WM_NCDESTROY: {
            if (st && st->hwnd == h) {
                if (st->font) DeleteObject(st->font);
                g_state.reset();  // st is dangling after this line
            }
            break;
        }
    }
    return DefWindowProcW(h, m, w, l);
}

bool ensureClass(HINSTANCE hinst) {
    static bool registered = false;
    if (registered) return true;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = &WndProc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_BTNFACE + 1));
    wc.lpszClassName = kClassName;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    registered = true;
    return true;
}

}  // namespace

void SettingsWindow::show(HWND owner, HINSTANCE hinst, Callbacks callbacks) {
    if (g_state && g_state->hwnd && IsWindow(g_state->hwnd)) {
        g_state->callbacks = std::move(callbacks);
        loadFromCallbacks(*g_state);
        if (IsIconic(g_state->hwnd)) ShowWindow(g_state->hwnd, SW_RESTORE);
        SetForegroundWindow(g_state->hwnd);
        return;
    }
    if (!ensureClass(hinst)) return;

    g_state = std::make_unique<State>();
    g_state->callbacks = std::move(callbacks);

    const UINT dpi = owner ? GetDpiForWindow(owner) : GetDpiForSystem();
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc{0, 0, MulDiv(620, static_cast<int>(dpi), 96), MulDiv(460, static_cast<int>(dpi), 96)};
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpi);

    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    RECT ownerRc;
    if (owner && GetWindowRect(owner, &ownerRc)) {
        x = ownerRc.left + MulDiv(40, static_cast<int>(dpi), 96);
        y = ownerRc.top + MulDiv(40, static_cast<int>(dpi), 96);
    }

    HWND hwnd = CreateWindowExW(0, kClassName, L"Settings", style, x, y, rc.right - rc.left, rc.bottom - rc.top,
                                owner, nullptr, hinst, nullptr);
    if (!hwnd) {
        g_state.reset();
        return;
    }
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
}
