#include "ui/DriveBrowserWindow.h"

#include <commctrl.h>

#include <algorithm>
#include <cstdio>

namespace {

constexpr wchar_t kClassName[] = L"WnampDriveBrowserWindow";

constexpr int kIdMyDrive = 1;
constexpr int kIdShared = 2;
constexpr int kIdUp = 3;
constexpr int kIdSearchEdit = 4;
constexpr int kIdSearch = 5;
constexpr int kIdList = 6;
constexpr int kIdPlay = 7;
constexpr int kIdAdd = 8;
constexpr int kIdAddAll = 9;
constexpr int kIdMore = 10;

struct Crumb {
    std::wstring id;
    std::wstring name;
};

struct State {
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    UINT dpi = 96;
    DriveBrowserWindow::Callbacks cb;

    HWND myDriveBtn = nullptr, sharedBtn = nullptr, upBtn = nullptr;
    HWND searchEdit = nullptr, searchBtn = nullptr;
    HWND pathLabel = nullptr, list = nullptr;
    HWND playBtn = nullptr, addBtn = nullptr, addAllBtn = nullptr, moreBtn = nullptr;
    HWND status = nullptr;

    std::vector<Crumb> crumbs;  // where we are; crumbs.front() is My Drive or Shared with me
    bool searchMode = false;
    std::wstring searchText;
    std::vector<gdrive::File> items;  // what the list shows, in order
    std::wstring nextPageToken;
    bool loading = false;
};

std::unique_ptr<State> g_state;
unsigned g_requestSeq = 0;  // global, so an answer for a closed window (or an older request) is ignored

int scaled(const State& st, int v) { return MulDiv(v, static_cast<int>(st.dpi), 96); }

std::wstring sizeText(const gdrive::File& f) {
    if (f.folder) return L"Folder";
    if (f.size < 0) return L"";
    wchar_t buf[32];
    if (f.size < 1024 * 1024) swprintf_s(buf, L"%lld KB", (f.size + 1023) / 1024);
    else swprintf_s(buf, L"%.1f MB", static_cast<double>(f.size) / (1024.0 * 1024.0));
    return buf;
}

void setStatus(State& st, const std::wstring& text) { SetWindowTextW(st.status, text.c_str()); }

void updatePath(State& st) {
    std::wstring path;
    if (st.searchMode) {
        path = L"Search results for \"" + st.searchText + L"\"";
    } else {
        for (size_t i = 0; i < st.crumbs.size(); ++i) path += (i ? L"  ›  " : L"") + st.crumbs[i].name;
    }
    SetWindowTextW(st.pathLabel, path.c_str());
    EnableWindow(st.upBtn, st.searchMode || st.crumbs.size() > 1);
}

void updateButtons(State& st) {
    const bool anySong = std::any_of(st.items.begin(), st.items.end(), [](const gdrive::File& f) { return !f.folder; });
    EnableWindow(st.addAllBtn, anySong && !st.loading);
    EnableWindow(st.moreBtn, !st.nextPageToken.empty() && !st.loading);
    const bool selection = ListView_GetSelectedCount(st.list) > 0;
    EnableWindow(st.playBtn, selection);
    EnableWindow(st.addBtn, selection);
}

void appendRows(State& st, size_t from) {
    SendMessageW(st.list, WM_SETREDRAW, FALSE, 0);
    for (size_t i = from; i < st.items.size(); ++i) {
        const gdrive::File& f = st.items[i];
        std::wstring name = f.folder ? L"\U0001F4C1 " + f.name : f.name;
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = name.data();
        const int row = ListView_InsertItem(st.list, &item);
        std::wstring size = sizeText(f);
        ListView_SetItemText(st.list, row, 1, size.data());
    }
    SendMessageW(st.list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(st.list, nullptr, TRUE);
}

void statusForList(State& st) {
    const size_t folders = static_cast<size_t>(
        std::count_if(st.items.begin(), st.items.end(), [](const gdrive::File& f) { return f.folder; }));
    const size_t songs = st.items.size() - folders;
    std::wstring text;
    if (st.items.empty()) {
        text = st.searchMode ? L"No songs found." : L"No folders or songs here.";
    } else {
        text = std::to_wstring(songs) + (songs == 1 ? L" song" : L" songs");
        if (!st.searchMode) text += L", " + std::to_wstring(folders) + (folders == 1 ? L" folder" : L" folders");
        text += L". Double-click a folder to open it, a song to play it.";
    }
    if (!st.nextPageToken.empty()) text += L" More available.";
    setStatus(st, text);
}

// Loads the current folder or search; `more` appends the next page instead of starting over.
void load(State& st, bool more) {
    if (!st.cb.drive || !st.cb.runAsync) return;
    if (more && st.nextPageToken.empty()) return;
    if (!more) {
        ListView_DeleteAllItems(st.list);
        st.items.clear();
        st.nextPageToken.clear();
    }
    updatePath(st);
    st.loading = true;
    updateButtons(st);
    setStatus(st, L"Loading...");

    const unsigned seq = ++g_requestSeq;
    auto drive = st.cb.drive;
    const bool search = st.searchMode;
    const std::wstring target = search ? st.searchText : st.crumbs.back().id;
    const std::wstring pageToken = more ? st.nextPageToken : std::wstring();
    auto listing = std::make_shared<gdrive::Listing>();
    auto error = std::make_shared<std::wstring>();
    auto ok = std::make_shared<bool>(false);
    st.cb.runAsync(
        [drive, search, target, pageToken, listing, error, ok] {
            *ok = search ? drive->searchAudio(target, pageToken, *listing, *error)
                         : drive->listFolder(target, pageToken, *listing, *error);
        },
        [seq, listing, error, ok] {
            State* cur = g_state.get();
            if (!cur || !cur->hwnd || seq != g_requestSeq) return;  // closed, or a newer request replaced this one
            cur->loading = false;
            if (!*ok) {
                setStatus(*cur, L"Could not load from Google Drive: " + *error);
                updateButtons(*cur);
                return;
            }
            const size_t from = cur->items.size();
            for (auto& f : listing->files) cur->items.push_back(std::move(f));
            cur->nextPageToken = listing->nextPageToken;
            appendRows(*cur, from);
            statusForList(*cur);
            updateButtons(*cur);
        });
}

void goRoot(State& st, const wchar_t* id, const wchar_t* name) {
    st.searchMode = false;
    st.crumbs = {Crumb{id, name}};
    load(st, false);
}

void openFolder(State& st, const gdrive::File& folder) {
    if (st.searchMode) return;  // search results hold songs only
    st.crumbs.push_back(Crumb{folder.id, folder.name});
    load(st, false);
}

void goUp(State& st) {
    if (st.searchMode) st.searchMode = false;
    else if (st.crumbs.size() > 1) st.crumbs.pop_back();
    else return;
    load(st, false);
}

void startSearch(State& st) {
    const int len = GetWindowTextLengthW(st.searchEdit);
    std::wstring text(static_cast<size_t>(len) + 1, L'\0');
    GetWindowTextW(st.searchEdit, text.data(), len + 1);
    text.resize(static_cast<size_t>(len));
    const size_t a = text.find_first_not_of(L" \t"), b = text.find_last_not_of(L" \t");
    text = a == std::wstring::npos ? std::wstring() : text.substr(a, b - a + 1);
    if (text.empty()) {
        if (st.searchMode) goUp(st);  // an empty search goes back to the folder
        return;
    }
    st.searchMode = true;
    st.searchText = text;
    load(st, false);
}

std::vector<DriveBrowserWindow::Song> selectedSongs(State& st) {
    std::vector<DriveBrowserWindow::Song> songs;
    for (int i = ListView_GetNextItem(st.list, -1, LVNI_SELECTED); i >= 0;
         i = ListView_GetNextItem(st.list, i, LVNI_SELECTED)) {
        if (static_cast<size_t>(i) >= st.items.size()) continue;
        const gdrive::File& f = st.items[static_cast<size_t>(i)];
        if (!f.folder) songs.push_back({f.id, f.name});
    }
    return songs;
}

// Enter on the list / double-click: a folder opens, songs play.
void activateSelection(State& st) {
    const int first = ListView_GetNextItem(st.list, -1, LVNI_SELECTED);
    if (first < 0 || static_cast<size_t>(first) >= st.items.size()) return;
    const gdrive::File& f = st.items[static_cast<size_t>(first)];
    if (f.folder) {
        openFolder(st, f);
        return;
    }
    const auto songs = selectedSongs(st);
    if (!songs.empty() && st.cb.play) st.cb.play(songs);
}

void layout(State& st) {
    RECT rc;
    GetClientRect(st.hwnd, &rc);
    const int w = rc.right, h = rc.bottom;
    const int pad = scaled(st, 10), gap = scaled(st, 6), btnH = scaled(st, 26), textH = scaled(st, 18);
    int x = pad;
    auto place = [&](HWND c, int width) {
        MoveWindow(c, x, pad, width, btnH, TRUE);
        x += width + gap;
    };
    place(st.myDriveBtn, scaled(st, 84));
    place(st.sharedBtn, scaled(st, 116));
    place(st.upBtn, scaled(st, 56));
    const int searchBtnW = scaled(st, 76);
    const int editW = std::max(scaled(st, 60), w - pad - searchBtnW - gap - x);
    MoveWindow(st.searchEdit, x, pad + 1, editW, btnH - 2, TRUE);
    MoveWindow(st.searchBtn, x + editW + gap, pad, searchBtnW, btnH, TRUE);

    const int pathY = pad + btnH + gap;
    MoveWindow(st.pathLabel, pad, pathY, w - 2 * pad, textH, TRUE);
    const int listY = pathY + textH + gap / 2;
    const int statusY = h - pad - textH;
    const int buttonsY = statusY - gap - btnH;
    const int listH = std::max(scaled(st, 40), buttonsY - gap - listY);
    MoveWindow(st.list, pad, listY, w - 2 * pad, listH, TRUE);
    const int sizeColW = scaled(st, 90);
    ListView_SetColumnWidth(st.list, 1, sizeColW);
    ListView_SetColumnWidth(st.list, 0, std::max(scaled(st, 100), w - 2 * pad - sizeColW - GetSystemMetrics(SM_CXVSCROLL) - 4));

    x = pad;
    auto placeBottom = [&](HWND c, int width) {
        MoveWindow(c, x, buttonsY, width, btnH, TRUE);
        x += width + gap;
    };
    placeBottom(st.playBtn, scaled(st, 76));
    placeBottom(st.addBtn, scaled(st, 116));
    placeBottom(st.addAllBtn, scaled(st, 136));
    placeBottom(st.moreBtn, scaled(st, 96));
    MoveWindow(st.status, pad, statusY, w - 2 * pad, textH, TRUE);
}

void applyFont(State& st) {
    if (st.font) DeleteObject(st.font);
    st.font = CreateFontW(-MulDiv(9, static_cast<int>(st.dpi), 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    for (HWND c : {st.myDriveBtn, st.sharedBtn, st.upBtn, st.searchEdit, st.searchBtn, st.pathLabel, st.list,
                   st.playBtn, st.addBtn, st.addAllBtn, st.moreBtn, st.status})
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(st.font), TRUE);
}

// Enter in the search box searches.
LRESULT CALLBACK SearchSubclass(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_KEYDOWN && w == VK_RETURN) {
        if (g_state) startSearch(*g_state);
        return 0;
    }
    if (m == WM_CHAR && (w == L'\r' || w == L'\n')) return 0;  // no beep
    return DefSubclassProc(h, m, w, l);
}

HWND button(HWND parent, HINSTANCE hi, int id, const wchar_t* text) {
    return CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 10, 10, parent,
                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hi, nullptr);
}

void buildControls(State& st, HWND h, HINSTANCE hi) {
    st.myDriveBtn = button(h, hi, kIdMyDrive, L"My Drive");
    st.sharedBtn = button(h, hi, kIdShared, L"Shared with me");
    st.upBtn = button(h, hi, kIdUp, L"Up");
    st.searchEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                    0, 0, 10, 10, h, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSearchEdit)), hi,
                                    nullptr);
    SendMessageW(st.searchEdit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Search songs in your Drive"));
    SetWindowSubclass(st.searchEdit, SearchSubclass, 1, 0);
    st.searchBtn = button(h, hi, kIdSearch, L"Search");
    st.pathLabel = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS | SS_NOPREFIX, 0, 0, 10, 10,
                                   h, nullptr, hi, nullptr);
    st.list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS, 0, 0, 10, 10, h,
                              reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdList)), hi, nullptr);
    ListView_SetExtendedListViewStyle(st.list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    LVCOLUMNW col{};
    col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
    col.fmt = LVCFMT_LEFT;
    col.cx = 300;
    col.pszText = const_cast<wchar_t*>(L"Name");
    ListView_InsertColumn(st.list, 0, &col);
    col.fmt = LVCFMT_RIGHT;
    col.cx = 90;
    col.pszText = const_cast<wchar_t*>(L"Size");
    ListView_InsertColumn(st.list, 1, &col);
    st.playBtn = button(h, hi, kIdPlay, L"Play");
    st.addBtn = button(h, hi, kIdAdd, L"Add to playlist");
    st.addAllBtn = button(h, hi, kIdAddAll, L"Add all to playlist");
    st.moreBtn = button(h, hi, kIdMore, L"Load more");
    st.status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS | SS_NOPREFIX, 0, 0, 10, 10, h,
                                nullptr, hi, nullptr);
    applyFont(st);
    layout(st);
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    State* st = g_state.get();
    switch (m) {
        case WM_CREATE: {
            if (!st) return -1;
            st->hwnd = h;
            st->dpi = GetDpiForWindow(h);
            buildControls(*st, h, reinterpret_cast<const CREATESTRUCTW*>(l)->hInstance);
            goRoot(*st, gdrive::GoogleDrive::kMyDrive, L"My Drive");
            return 0;
        }
        case WM_SIZE:
            if (st && st->list) layout(*st);
            return 0;
        case WM_GETMINMAXINFO: {
            const UINT dpi = st ? st->dpi : GetDpiForWindow(h);
            auto* mmi = reinterpret_cast<MINMAXINFO*>(l);
            mmi->ptMinTrackSize.x = MulDiv(560, static_cast<int>(dpi), 96);
            mmi->ptMinTrackSize.y = MulDiv(300, static_cast<int>(dpi), 96);
            return 0;
        }
        case WM_COMMAND: {
            if (!st) break;
            const int id = LOWORD(w);
            if (HIWORD(w) != BN_CLICKED) break;
            switch (id) {
                case kIdMyDrive: goRoot(*st, gdrive::GoogleDrive::kMyDrive, L"My Drive"); break;
                case kIdShared: goRoot(*st, gdrive::GoogleDrive::kSharedWithMe, L"Shared with me"); break;
                case kIdUp: goUp(*st); break;
                case kIdSearch: startSearch(*st); break;
                case kIdMore: load(*st, true); break;
                case kIdPlay: {
                    const auto songs = selectedSongs(*st);
                    if (!songs.empty()) { if (st->cb.play) st->cb.play(songs); }
                    else activateSelection(*st);  // only a folder is selected: open it
                    break;
                }
                case kIdAdd: {
                    const auto songs = selectedSongs(*st);
                    if (!songs.empty() && st->cb.add) {
                        st->cb.add(songs);
                        setStatus(*st, L"Added " + std::to_wstring(songs.size()) +
                                           (songs.size() == 1 ? L" song" : L" songs") + L" to the playlist.");
                    }
                    break;
                }
                case kIdAddAll: {
                    std::vector<DriveBrowserWindow::Song> songs;
                    for (const auto& f : st->items)
                        if (!f.folder) songs.push_back({f.id, f.name});
                    if (!songs.empty() && st->cb.add) {
                        st->cb.add(songs);
                        setStatus(*st, L"Added " + std::to_wstring(songs.size()) +
                                           (songs.size() == 1 ? L" song" : L" songs") + L" to the playlist.");
                    }
                    break;
                }
                default: break;
            }
            return 0;
        }
        case WM_NOTIFY: {
            if (!st) break;
            const auto* hdr = reinterpret_cast<const NMHDR*>(l);
            if (hdr->idFrom != static_cast<UINT_PTR>(kIdList)) break;
            if (hdr->code == NM_DBLCLK) {
                activateSelection(*st);
            } else if (hdr->code == LVN_KEYDOWN) {
                const auto* key = reinterpret_cast<const NMLVKEYDOWN*>(l);
                if (key->wVKey == VK_RETURN) activateSelection(*st);
                else if (key->wVKey == VK_BACK) goUp(*st);
            } else if (hdr->code == LVN_ITEMCHANGED) {
                updateButtons(*st);
            }
            return 0;
        }
        case WM_DPICHANGED: {
            if (!st) break;
            st->dpi = HIWORD(w);
            const RECT* r = reinterpret_cast<const RECT*>(l);
            applyFont(*st);
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(h);
            return 0;
        case WM_NCDESTROY:
            if (st && st->hwnd == h) {
                RemoveWindowSubclass(st->searchEdit, SearchSubclass, 1);
                if (st->font) DeleteObject(st->font);
                g_state.reset();
            }
            break;
    }
    return DefWindowProcW(h, m, w, l);
}

bool ensureClass(HINSTANCE hinst) {
    static bool registered = false;
    if (registered) return true;
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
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

void DriveBrowserWindow::show(HWND owner, HINSTANCE hinst, Callbacks callbacks) {
    if (g_state && g_state->hwnd && IsWindow(g_state->hwnd)) {
        g_state->cb = std::move(callbacks);
        if (IsIconic(g_state->hwnd)) ShowWindow(g_state->hwnd, SW_RESTORE);
        SetForegroundWindow(g_state->hwnd);
        return;
    }
    if (!ensureClass(hinst)) return;
    g_state = std::make_unique<State>();
    g_state->cb = std::move(callbacks);

    const UINT dpi = owner ? GetDpiForWindow(owner) : GetDpiForSystem();
    const DWORD style = WS_OVERLAPPEDWINDOW;
    RECT rc{0, 0, MulDiv(640, static_cast<int>(dpi), 96), MulDiv(480, static_cast<int>(dpi), 96)};
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpi);
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    RECT ownerRc;
    if (owner && GetWindowRect(owner, &ownerRc)) {
        x = ownerRc.left + MulDiv(30, static_cast<int>(dpi), 96);
        y = ownerRc.top + MulDiv(30, static_cast<int>(dpi), 96);
    }
    HWND hwnd = CreateWindowExW(0, kClassName, L"Google Drive", style, x, y, rc.right - rc.left, rc.bottom - rc.top,
                                owner, nullptr, hinst, nullptr);
    if (!hwnd) {
        g_state.reset();
        return;
    }
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
}
