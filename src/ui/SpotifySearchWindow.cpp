#include "ui/SpotifySearchWindow.h"

#include <commctrl.h>

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <memory>

namespace {

constexpr wchar_t kClassName[] = L"WnampSpotifySearchWindow";

constexpr int kIdQuery = 1;
constexpr int kIdSearchBtn = 2;
constexpr int kIdList = 3;
constexpr int kIdMoreBtn = 4;
constexpr int kIdPlayBtn = 5;
constexpr int kIdStatus = 6;

struct State {
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    UINT dpi = 96;
    SpotifySearchWindow::Callbacks callbacks;

    HWND queryEdit = nullptr;
    HWND searchBtn = nullptr;
    HWND list = nullptr;
    HWND moreBtn = nullptr;
    HWND playBtn = nullptr;
    HWND status = nullptr;
    WNDPROC oldEditProc = nullptr;

    std::vector<spotify::Track> tracks;
    std::wstring lastQuery;
    bool hasMore = false;
    bool busy = false;
    unsigned serial = 0;  // bumps per search so a late answer for an older search is dropped
};

std::unique_ptr<State> g_state;
unsigned g_nextSerial = 0;  // global, so a stale answer can never match a re-opened window

int scaled(const State& st, int value) { return MulDiv(value, int(st.dpi), 96); }

std::wstring formatTime(int ms) {
    const int total = ms / 1000;
    wchar_t buf[32];
    swprintf_s(buf, L"%d:%02d", total / 60, total % 60);
    return buf;
}

void setStatus(State& st, const std::wstring& text) { SetWindowTextW(st.status, text.c_str()); }

void updateButtons(State& st) {
    EnableWindow(st.searchBtn, !st.busy);
    EnableWindow(st.moreBtn, !st.busy && st.hasMore);
    EnableWindow(st.playBtn, ListView_GetNextItem(st.list, -1, LVNI_SELECTED) >= 0);
}

void layout(State& st) {
    RECT rc;
    GetClientRect(st.hwnd, &rc);
    const int m = scaled(st, 10), rowH = scaled(st, 24), btnW = scaled(st, 90);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    MoveWindow(st.searchBtn, w - m - btnW, m, btnW, rowH, TRUE);
    MoveWindow(st.queryEdit, m, m, w - 3 * m - btnW, rowH, TRUE);
    const int bottomY = h - m - rowH;
    MoveWindow(st.list, m, 2 * m + rowH, w - 2 * m, bottomY - m - (2 * m + rowH), TRUE);
    MoveWindow(st.playBtn, w - m - btnW, bottomY, btnW, rowH, TRUE);
    MoveWindow(st.moreBtn, w - 2 * m - 2 * btnW, bottomY, btnW, rowH, TRUE);
    MoveWindow(st.status, m, bottomY + scaled(st, 4), w - 4 * m - 2 * btnW, rowH, TRUE);

    // Title takes the slack; the other columns keep a fixed share.
    const int listW = w - 2 * m - GetSystemMetrics(SM_CXVSCROLL) - 4;
    const int timeW = scaled(st, 52), artistW = scaled(st, 150), albumW = scaled(st, 150);
    ListView_SetColumnWidth(st.list, 0, std::max(scaled(st, 120), listW - timeW - artistW - albumW));
    ListView_SetColumnWidth(st.list, 1, artistW);
    ListView_SetColumnWidth(st.list, 2, albumW);
    ListView_SetColumnWidth(st.list, 3, timeW);
}

void applyFont(State& st) {
    if (st.font) DeleteObject(st.font);
    st.font = CreateFontW(-MulDiv(9, int(st.dpi), 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                          L"Segoe UI");
    for (HWND h : {st.queryEdit, st.searchBtn, st.list, st.moreBtn, st.playBtn, st.status})
        if (h) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(st.font), TRUE);
}

void appendRows(State& st, size_t firstNew) {
    for (size_t i = firstNew; i < st.tracks.size(); ++i) {
        const spotify::Track& t = st.tracks[i];
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = int(i);
        item.pszText = const_cast<wchar_t*>(t.title.c_str());
        const int row = ListView_InsertItem(st.list, &item);
        ListView_SetItemText(st.list, row, 1, const_cast<wchar_t*>(t.artist.c_str()));
        ListView_SetItemText(st.list, row, 2, const_cast<wchar_t*>(t.album.c_str()));
        const std::wstring time = formatTime(t.durationMs);
        ListView_SetItemText(st.list, row, 3, const_cast<wchar_t*>(time.c_str()));
    }
}

void runSearch(State& st, bool more) {
    if (st.busy || !st.callbacks.search) return;
    std::wstring query;
    if (more) {
        query = st.lastQuery;
    } else {
        wchar_t buf[512] = {};
        GetWindowTextW(st.queryEdit, buf, 512);
        query = buf;
        while (!query.empty() && iswspace(query.back())) query.pop_back();
        size_t lead = 0;
        while (lead < query.size() && iswspace(query[lead])) ++lead;
        query.erase(0, lead);
    }
    if (query.empty()) { setStatus(st, L"Type something to search for."); return; }

    const int offset = more ? int(st.tracks.size()) : 0;
    if (!more) {
        st.tracks.clear();
        ListView_DeleteAllItems(st.list);
        st.hasMore = false;
    }
    st.lastQuery = query;
    st.busy = true;
    const unsigned serial = st.serial = ++g_nextSerial;
    setStatus(st, L"Searching...");
    updateButtons(st);

    st.callbacks.search(query, offset, [serial, more](SpotifySearchWindow::SearchResult result) {
        State* cur = g_state.get();
        if (!cur || cur->serial != serial) return;  // window closed or a newer search started
        cur->busy = false;
        if (!result.ok) {
            setStatus(*cur, result.error.empty() ? L"Search failed." : result.error);
        } else {
            const size_t first = cur->tracks.size();
            cur->tracks.insert(cur->tracks.end(), result.tracks.begin(), result.tracks.end());
            cur->hasMore = result.hasMore;
            appendRows(*cur, first);
            if (cur->tracks.empty()) setStatus(*cur, L"No tracks found.");
            else setStatus(*cur, std::to_wstring(cur->tracks.size()) + L" tracks. Double-click to play.");
            if (!more && !cur->tracks.empty()) ListView_SetItemState(cur->list, 0, LVIS_SELECTED | LVIS_FOCUSED,
                                                                      LVIS_SELECTED | LVIS_FOCUSED);
        }
        updateButtons(*cur);
    });
}

void playSelected(State& st) {
    const int sel = ListView_GetNextItem(st.list, -1, LVNI_SELECTED);
    if (sel < 0 || size_t(sel) >= st.tracks.size() || !st.callbacks.play) return;
    st.callbacks.play(st.tracks[size_t(sel)]);
}

// Enter in the search box starts the search (a plain EDIT does not forward it).
LRESULT CALLBACK QueryEditProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    State* st = g_state.get();
    if (st && m == WM_CHAR && w == VK_RETURN) {
        runSearch(*st, false);
        return 0;
    }
    return CallWindowProcW(st ? st->oldEditProc : DefWindowProcW, h, m, w, l);
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    State* st = g_state.get();
    switch (m) {
        case WM_CREATE: {
            if (!st) return -1;
            st->hwnd = h;
            st->dpi = GetDpiForWindow(h);
            const HINSTANCE hi = reinterpret_cast<const CREATESTRUCTW*>(l)->hInstance;

            INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES};
            InitCommonControlsEx(&icc);

            st->queryEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 10, 10, h,
                                            reinterpret_cast<HMENU>(INT_PTR(kIdQuery)), hi, nullptr);
            SendMessageW(st->queryEdit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Search Spotify tracks"));
            st->oldEditProc = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(st->queryEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&QueryEditProc)));
            st->searchBtn = CreateWindowExW(0, L"BUTTON", L"Search", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                            0, 0, 10, 10, h, reinterpret_cast<HMENU>(INT_PTR(kIdSearchBtn)), hi, nullptr);
            st->list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                                       WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL |
                                           LVS_SHOWSELALWAYS,
                                       0, 0, 10, 10, h, reinterpret_cast<HMENU>(INT_PTR(kIdList)), hi, nullptr);
            ListView_SetExtendedListViewStyle(st->list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
            const wchar_t* titles[] = {L"Title", L"Artist", L"Album", L"Time"};
            for (int i = 0; i < 4; ++i) {
                LVCOLUMNW col{};
                col.mask = LVCF_TEXT | LVCF_WIDTH;
                col.pszText = const_cast<wchar_t*>(titles[i]);
                col.cx = 100;
                ListView_InsertColumn(st->list, i, &col);
            }
            st->moreBtn = CreateWindowExW(0, L"BUTTON", L"More results", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED,
                                          0, 0, 10, 10, h, reinterpret_cast<HMENU>(INT_PTR(kIdMoreBtn)), hi, nullptr);
            st->playBtn = CreateWindowExW(0, L"BUTTON", L"Play", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED, 0, 0,
                                          10, 10, h, reinterpret_cast<HMENU>(INT_PTR(kIdPlayBtn)), hi, nullptr);
            st->status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS, 0, 0, 10, 10, h,
                                         reinterpret_cast<HMENU>(INT_PTR(kIdStatus)), hi, nullptr);
            applyFont(*st);
            layout(*st);
            setStatus(*st, L"Type a song, artist or album and press Enter.");
            SetFocus(st->queryEdit);
            return 0;
        }
        case WM_SIZE:
            if (st && st->list) layout(*st);
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(l);
            const UINT dpi = st ? st->dpi : 96;
            mmi->ptMinTrackSize.x = MulDiv(520, int(dpi), 96);
            mmi->ptMinTrackSize.y = MulDiv(300, int(dpi), 96);
            return 0;
        }
        case WM_COMMAND: {
            if (!st) break;
            const int id = LOWORD(w), code = HIWORD(w);
            if (id == kIdSearchBtn && code == BN_CLICKED) runSearch(*st, false);
            else if (id == kIdMoreBtn && code == BN_CLICKED) runSearch(*st, true);
            else if (id == kIdPlayBtn && code == BN_CLICKED) playSelected(*st);
            return 0;
        }
        case WM_NOTIFY: {
            if (!st) break;
            const auto* hdr = reinterpret_cast<const NMHDR*>(l);
            if (hdr->idFrom != UINT_PTR(kIdList)) break;
            if (hdr->code == LVN_ITEMCHANGED) updateButtons(*st);
            else if (hdr->code == NM_DBLCLK) playSelected(*st);
            else if (hdr->code == LVN_KEYDOWN &&
                     reinterpret_cast<const NMLVKEYDOWN*>(l)->wVKey == VK_RETURN) playSelected(*st);
            return 0;
        }
        case WM_DPICHANGED: {
            if (!st) break;
            st->dpi = HIWORD(w);
            const RECT* r = reinterpret_cast<const RECT*>(l);
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            applyFont(*st);
            layout(*st);
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(h);
            return 0;
        case WM_NCDESTROY: {
            if (st && st->hwnd == h) {
                if (st->font) DeleteObject(st->font);
                g_state.reset();  // st is dangling after this line; late search answers see g_state == null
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
    wc.hbrBackground = reinterpret_cast<HBRUSH>(INT_PTR(COLOR_BTNFACE + 1));
    wc.lpszClassName = kClassName;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    registered = true;
    return true;
}

}  // namespace

void SpotifySearchWindow::show(HWND owner, HINSTANCE hinst, Callbacks callbacks) {
    if (g_state && g_state->hwnd && IsWindow(g_state->hwnd)) {
        g_state->callbacks = std::move(callbacks);
        if (IsIconic(g_state->hwnd)) ShowWindow(g_state->hwnd, SW_RESTORE);
        SetForegroundWindow(g_state->hwnd);
        SetFocus(g_state->queryEdit);
        return;
    }
    if (!ensureClass(hinst)) return;

    g_state = std::make_unique<State>();
    g_state->callbacks = std::move(callbacks);

    const UINT dpi = owner ? GetDpiForWindow(owner) : GetDpiForSystem();
    const DWORD style = WS_OVERLAPPEDWINDOW;
    RECT rc{0, 0, MulDiv(680, int(dpi), 96), MulDiv(440, int(dpi), 96)};
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpi);

    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    RECT ownerRc;
    if (owner && GetWindowRect(owner, &ownerRc)) {
        x = ownerRc.left + MulDiv(40, int(dpi), 96);
        y = ownerRc.top + MulDiv(40, int(dpi), 96);
    }
    HWND hwnd = CreateWindowExW(0, kClassName, L"Spotify", style, x, y, rc.right - rc.left, rc.bottom - rc.top, owner,
                                nullptr, hinst, nullptr);
    if (!hwnd) {
        g_state.reset();
        return;
    }
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
}
