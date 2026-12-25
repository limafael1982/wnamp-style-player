#include "ui/RadioWindow.h"

#include <commctrl.h>

#include <algorithm>
#include <memory>

#include "net/SomaFm.h"

namespace {

constexpr wchar_t kClassName[] = L"WnampRadioWindow";

constexpr int kIdTab = 1;
constexpr int kIdListStations = 2;
constexpr int kIdListSoma = 3;
constexpr int kIdReloadBtn = 4;
constexpr int kIdAppendBtn = 5;
constexpr int kIdPlayBtn = 6;
constexpr int kIdStatus = 7;

// Which column a list is sorted by, chosen by clicking its header. -1 = original order.
struct SortOrder {
    int column = -1;
    bool ascending = true;
};

struct State {
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    UINT dpi = 96;
    RadioWindow::Callbacks callbacks;

    HWND tab = nullptr;
    HWND listStations = nullptr;
    HWND listSoma = nullptr;
    HWND reloadBtn = nullptr;  // SomaFM tab only
    HWND appendBtn = nullptr;
    HWND playBtn = nullptr;
    HWND status = nullptr;

    int tabIndex = 0;  // 0 = my stations, 1 = SomaFM
    std::vector<radio::Station> stations;  // the window's own copy, so sorting does not reorder Settings
    SortOrder stationSort;
    SortOrder somaSort;
};

std::unique_ptr<State> g_state;
std::vector<net::RadioChannel> g_somaChannels;  // kept when the window closes, so it is downloaded once
bool g_somaLoading = false;
unsigned g_playSerial = 0;  // bumps per "Play now", so a slow answer cannot replace a later choice

int scaled(const State& st, int value) { return MulDiv(value, int(st.dpi), 96); }

void setStatus(State& st, const std::wstring& text) { SetWindowTextW(st.status, text.c_str()); }

HWND activeList(const State& st) { return st.tabIndex == 0 ? st.listStations : st.listSoma; }

void updateButtons(State& st) {
    const bool selected = ListView_GetNextItem(activeList(st), -1, LVNI_SELECTED) >= 0;
    EnableWindow(st.playBtn, selected);
    EnableWindow(st.appendBtn, selected);
    EnableWindow(st.reloadBtn, !g_somaLoading);
}

void showListStatus(State& st) {
    if (st.tabIndex == 0)
        setStatus(st, st.stations.empty() ? L"No stations. Add some in Settings > Radios."
                                          : std::to_wstring(st.stations.size()) + L" stations. Double-click to play.");
    else if (g_somaLoading)
        setStatus(st, L"Loading the SomaFM channels...");
    else
        setStatus(st, std::to_wstring(g_somaChannels.size()) + L" channels. Double-click to play.");
}

void layout(State& st) {
    RECT rc;
    GetClientRect(st.hwnd, &rc);
    const int m = scaled(st, 10), rowH = scaled(st, 24), btnW = scaled(st, 90), tabH = scaled(st, 28);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;

    MoveWindow(st.tab, m, m, w - 2 * m, tabH, TRUE);
    const int listY = 2 * m + tabH;
    const int bottomY = h - m - rowH;
    const int listH = std::max(scaled(st, 40), bottomY - m - listY);
    for (HWND l : {st.listStations, st.listSoma}) MoveWindow(l, m, listY, w - 2 * m, listH, TRUE);

    // Bottom row, right to left: Play now, Append to playlist, [Reload]; the status takes the rest.
    int x = w - m - btnW;
    MoveWindow(st.playBtn, x, bottomY, btnW, rowH, TRUE);
    const int appendW = scaled(st, 130);
    x -= m + appendW;
    MoveWindow(st.appendBtn, x, bottomY, appendW, rowH, TRUE);
    if (st.tabIndex == 1) {
        x -= m + btnW;
        MoveWindow(st.reloadBtn, x, bottomY, btnW, rowH, TRUE);
    }
    MoveWindow(st.status, m, bottomY + scaled(st, 4), std::max(scaled(st, 40), x - 2 * m), rowH, TRUE);

    const int listW = w - 2 * m - GetSystemMetrics(SM_CXVSCROLL) - 4;
    const int nameW = scaled(st, 190), genreW = scaled(st, 130);
    ListView_SetColumnWidth(st.listStations, 0, nameW);
    ListView_SetColumnWidth(st.listStations, 1, std::max(scaled(st, 120), listW - nameW));
    ListView_SetColumnWidth(st.listSoma, 0, nameW);
    ListView_SetColumnWidth(st.listSoma, 1, genreW);
    ListView_SetColumnWidth(st.listSoma, 2, std::max(scaled(st, 120), listW - nameW - genreW));
}

void updateVisibility(State& st) {
    ShowWindow(st.listStations, st.tabIndex == 0 ? SW_SHOW : SW_HIDE);
    ShowWindow(st.listSoma, st.tabIndex == 1 ? SW_SHOW : SW_HIDE);
    ShowWindow(st.reloadBtn, st.tabIndex == 1 ? SW_SHOW : SW_HIDE);
    layout(st);
    updateButtons(st);
}

void applyFont(State& st) {
    if (st.font) DeleteObject(st.font);
    st.font = CreateFontW(-MulDiv(9, int(st.dpi), 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                          L"Segoe UI");
    for (HWND h : {st.tab, st.listStations, st.listSoma, st.reloadBtn, st.appendBtn, st.playBtn, st.status})
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(st.font), TRUE);
}

void addRow(HWND list, int row, std::initializer_list<const std::wstring*> cells) {
    int column = 0;
    for (const std::wstring* text : cells) {
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = row;
        item.iSubItem = column;
        item.pszText = const_cast<wchar_t*>(text->c_str());
        if (column == 0) ListView_InsertItem(list, &item);
        else ListView_SetItem(list, &item);
        ++column;
    }
}

void selectFirst(HWND list) {
    ListView_SetItemState(list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
}

// Case-insensitive, with numbers compared by value ("Radio 9" before "Radio 10").
bool textLess(const std::wstring& a, const std::wstring& b) {
    return CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS, a.c_str(), -1,
                           b.c_str(), -1, nullptr, nullptr, 0) == CSTR_LESS_THAN;
}

// The vectors themselves are sorted (not just the rows), so row N is always element N.
template <class Item, class Field>
void sortBy(std::vector<Item>& items, const SortOrder& order, Field field) {
    std::stable_sort(items.begin(), items.end(), [&](const Item& a, const Item& b) {
        return order.ascending ? textLess(field(a), field(b)) : textLess(field(b), field(a));
    });
}

void showSortArrow(HWND list, const SortOrder& order) {
    const HWND header = ListView_GetHeader(list);
    for (int i = 0; i < Header_GetItemCount(header); ++i) {
        HDITEMW item{};
        item.mask = HDI_FORMAT;
        if (!Header_GetItem(header, i, &item)) continue;
        item.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (i == order.column) item.fmt |= order.ascending ? HDF_SORTUP : HDF_SORTDOWN;
        Header_SetItem(header, i, &item);
    }
}

void selectRow(HWND list, int row) {
    ListView_SetItemState(list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(list, row, FALSE);
}

void fillStations(State& st) {
    if (st.stationSort.column >= 0)
        sortBy(st.stations, st.stationSort, [&](const radio::Station& s) -> const std::wstring& {
            return st.stationSort.column == 0 ? s.title : s.url;
        });
    ListView_DeleteAllItems(st.listStations);
    for (size_t i = 0; i < st.stations.size(); ++i)
        addRow(st.listStations, int(i), {&st.stations[i].title, &st.stations[i].url});
    selectFirst(st.listStations);
}

void fillSoma(State& st) {
    if (st.somaSort.column >= 0)
        sortBy(g_somaChannels, st.somaSort, [&](const net::RadioChannel& c) -> const std::wstring& {
            return st.somaSort.column == 0 ? c.title : st.somaSort.column == 1 ? c.genre : c.description;
        });
    ListView_DeleteAllItems(st.listSoma);
    for (size_t i = 0; i < g_somaChannels.size(); ++i) {
        const net::RadioChannel& c = g_somaChannels[i];
        addRow(st.listSoma, int(i), {&c.title, &c.genre, &c.description});
    }
    selectFirst(st.listSoma);
}

void loadSoma(State& st) {
    if (g_somaLoading) return;
    g_somaLoading = true;
    showListStatus(st);
    updateButtons(st);
    auto list = std::make_shared<std::vector<net::RadioChannel>>();
    st.callbacks.runAsync([list] { if (!net::fetchSomaChannels(*list)) list->clear(); },
                          [list] {
                              g_somaLoading = false;
                              const bool ok = !list->empty();
                              if (ok) g_somaChannels = std::move(*list);  // a failed reload keeps the old list
                              State* cur = g_state.get();
                              if (!cur) return;  // window closed meanwhile
                              if (ok) fillSoma(*cur);
                              if (cur->tabIndex == 1) {
                                  if (ok) showListStatus(*cur);
                                  else setStatus(*cur, L"Could not load the SomaFM channels (network?).");
                              }
                              updateButtons(*cur);
                          });
}

// A header click sorts by that column; a second click on it reverses the order. The selected row stays selected.
void sortByColumn(State& st, int column) {
    const HWND list = activeList(st);
    SortOrder& order = st.tabIndex == 0 ? st.stationSort : st.somaSort;
    order.ascending = order.column != column || !order.ascending;
    order.column = column;

    const int sel = ListView_GetNextItem(list, -1, LVNI_SELECTED);
    std::wstring selected;  // the address identifies the row across the re-sort
    if (st.tabIndex == 0) {
        if (sel >= 0 && size_t(sel) < st.stations.size()) selected = st.stations[size_t(sel)].url;
        fillStations(st);
        for (size_t i = 0; i < st.stations.size(); ++i)
            if (st.stations[i].url == selected) { selectRow(list, int(i)); break; }
    } else {
        if (sel >= 0 && size_t(sel) < g_somaChannels.size()) selected = g_somaChannels[size_t(sel)].playlistUrl;
        fillSoma(st);
        for (size_t i = 0; i < g_somaChannels.size(); ++i)
            if (g_somaChannels[i].playlistUrl == selected) { selectRow(list, int(i)); break; }
    }
    showSortArrow(list, order);
    updateButtons(st);
}

// Turns the selected row into a stream URL (a .pls/.m3u link has to be downloaded first) and plays or
// appends it. This still completes if the window is closed right after the click.
void useSelected(State& st, bool append) {
    const int sel = ListView_GetNextItem(activeList(st), -1, LVNI_SELECTED);
    if (sel < 0) return;
    std::wstring url, title;
    if (st.tabIndex == 0) {
        if (size_t(sel) >= st.stations.size()) return;
        url = st.stations[size_t(sel)].url;
        title = st.stations[size_t(sel)].title;
    } else {
        if (size_t(sel) >= g_somaChannels.size()) return;
        url = g_somaChannels[size_t(sel)].playlistUrl;
        title = L"SomaFM: " + g_somaChannels[size_t(sel)].title;
    }
    const unsigned serial = append ? 0 : ++g_playSerial;
    setStatus(st, (append ? L"Adding: " : L"Opening: ") + title);
    auto stream = std::make_shared<std::wstring>();
    st.callbacks.runAsync(
        [url, stream] { if (!net::resolveStreamUrl(url, *stream)) stream->clear(); },
        [stream, title, append, serial, use = append ? st.callbacks.append : st.callbacks.play] {
            if (!append && serial != g_playSerial) return;  // another station was chosen meanwhile
            const bool ok = !stream->empty();
            if (State* cur = g_state.get())
                setStatus(*cur, (!ok ? L"Could not open: " : append ? L"Added: " : L"Playing: ") + title);
            if (ok && use) use(*stream, title);
        });
}

void switchTab(State& st, int index) {
    if (index == st.tabIndex) return;
    st.tabIndex = index;
    updateVisibility(st);
    showListStatus(st);
    if (index == 1 && g_somaChannels.empty()) loadSoma(st);  // also retries after a failed download
}

HWND makeList(HWND parent, HINSTANCE hi, int id, std::initializer_list<const wchar_t*> columns) {
    HWND l = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                             WS_CHILD | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 10, 10,
                             parent, reinterpret_cast<HMENU>(INT_PTR(id)), hi, nullptr);
    ListView_SetExtendedListViewStyle(l, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    int i = 0;
    for (const wchar_t* name : columns) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH;
        col.pszText = const_cast<wchar_t*>(name);
        col.cx = 100;
        ListView_InsertColumn(l, i++, &col);
    }
    return l;
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    State* st = g_state.get();
    switch (m) {
        case WM_CREATE: {
            if (!st) return -1;
            st->hwnd = h;
            st->dpi = GetDpiForWindow(h);
            const HINSTANCE hi = reinterpret_cast<const CREATESTRUCTW*>(l)->hInstance;
            INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES};
            InitCommonControlsEx(&icc);

            st->tab = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS, 0, 0,
                                      10, 10, h, reinterpret_cast<HMENU>(INT_PTR(kIdTab)), hi, nullptr);
            for (int i = 0; i < 2; ++i) {
                TCITEMW ti{};
                ti.mask = TCIF_TEXT;
                ti.pszText = const_cast<wchar_t*>(i == 0 ? L"My stations" : L"SomaFM");
                TabCtrl_InsertItem(st->tab, i, &ti);
            }
            st->listStations = makeList(h, hi, kIdListStations, {L"Station", L"Address"});
            st->listSoma = makeList(h, hi, kIdListSoma, {L"Channel", L"Genre", L"Description"});
            auto makeButton = [&](int id, const wchar_t* text) {
                return CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 10, 10, h,
                                       reinterpret_cast<HMENU>(INT_PTR(id)), hi, nullptr);
            };
            st->reloadBtn = makeButton(kIdReloadBtn, L"Reload");
            st->appendBtn = makeButton(kIdAppendBtn, L"Append to playlist");
            st->playBtn = makeButton(kIdPlayBtn, L"Play now");
            st->status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS | SS_NOPREFIX, 0, 0,
                                         10, 10, h, reinterpret_cast<HMENU>(INT_PTR(kIdStatus)), hi, nullptr);
            applyFont(*st);
            fillStations(*st);
            fillSoma(*st);
            updateVisibility(*st);
            showListStatus(*st);
            return 0;
        }
        case WM_SETFOCUS:
            if (st && st->listStations) SetFocus(activeList(*st));
            return 0;
        case WM_SIZE:
            if (st && st->status) layout(*st);
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(l);
            const UINT dpi = st ? st->dpi : 96;
            mmi->ptMinTrackSize.x = MulDiv(500, int(dpi), 96);
            mmi->ptMinTrackSize.y = MulDiv(260, int(dpi), 96);
            return 0;
        }
        case WM_COMMAND: {
            if (!st || HIWORD(w) != BN_CLICKED) break;
            const int id = LOWORD(w);
            if (id == kIdPlayBtn) useSelected(*st, false);
            else if (id == kIdAppendBtn) useSelected(*st, true);
            else if (id == kIdReloadBtn) loadSoma(*st);
            return 0;
        }
        case WM_NOTIFY: {
            if (!st) break;
            const auto* hdr = reinterpret_cast<const NMHDR*>(l);
            if (hdr->idFrom == UINT_PTR(kIdTab)) {
                if (hdr->code == TCN_SELCHANGE) switchTab(*st, TabCtrl_GetCurSel(st->tab));
                return 0;
            }
            if (hdr->idFrom != UINT_PTR(kIdListStations) && hdr->idFrom != UINT_PTR(kIdListSoma)) break;
            if (hdr->code == LVN_ITEMCHANGED) updateButtons(*st);
            else if (hdr->code == LVN_COLUMNCLICK) sortByColumn(*st, reinterpret_cast<const NMLISTVIEW*>(l)->iSubItem);
            else if (hdr->code == NM_DBLCLK) useSelected(*st, false);
            else if (hdr->code == LVN_KEYDOWN &&
                     reinterpret_cast<const NMLVKEYDOWN*>(l)->wVKey == VK_RETURN) useSelected(*st, false);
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
        case WM_NCDESTROY:
            if (st && st->hwnd == h) {
                if (st->font) DeleteObject(st->font);
                g_state.reset();  // st is dangling after this line; late answers see g_state == null
            }
            break;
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

void RadioWindow::show(HWND owner, HINSTANCE hinst, std::vector<radio::Station> stations, Callbacks callbacks) {
    if (g_state && g_state->hwnd && IsWindow(g_state->hwnd)) {
        g_state->callbacks = std::move(callbacks);
        if (IsIconic(g_state->hwnd)) ShowWindow(g_state->hwnd, SW_RESTORE);
        SetForegroundWindow(g_state->hwnd);
        return;
    }
    if (!ensureClass(hinst)) return;

    g_state = std::make_unique<State>();
    g_state->callbacks = std::move(callbacks);
    g_state->stations = std::move(stations);

    const UINT dpi = owner ? GetDpiForWindow(owner) : GetDpiForSystem();
    const DWORD style = WS_OVERLAPPEDWINDOW;
    RECT rc{0, 0, MulDiv(640, int(dpi), 96), MulDiv(380, int(dpi), 96)};
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpi);
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    RECT ownerRc;
    if (owner && GetWindowRect(owner, &ownerRc)) {
        x = ownerRc.left + MulDiv(40, int(dpi), 96);
        y = ownerRc.top + MulDiv(40, int(dpi), 96);
    }
    HWND hwnd = CreateWindowExW(0, kClassName, L"Radio", style, x, y, rc.right - rc.left, rc.bottom - rc.top, owner,
                                nullptr, hinst, nullptr);
    if (!hwnd) {
        g_state.reset();
        return;
    }
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
}

void RadioWindow::setStations(std::vector<radio::Station> stations) {
    if (!g_state) return;
    g_state->stations = std::move(stations);
    fillStations(*g_state);
    if (g_state->tabIndex == 0) showListStatus(*g_state);
    updateButtons(*g_state);
}
