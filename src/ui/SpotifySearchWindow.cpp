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
constexpr int kIdListPl = 7;        // playlists list
constexpr int kIdListPlTracks = 8;  // tracks of the opened playlist
constexpr int kIdTab = 9;
constexpr int kIdBackBtn = 10;
constexpr int kIdPlayAllBtn = 11;
constexpr int kIdAppendBtn = 12;
constexpr size_t kPlayAllLimit = 1000;  // "Play all" stops fetching pages here

enum class View { Tracks, Playlists, PlaylistTracks };

const wchar_t* const kTrackColumns[] = {L"Title", L"Artist", L"Album", L"Time"};
const wchar_t* const kPlaylistColumns[] = {L"Playlist", L"Owner", L"Tracks"};

struct SortState {
    int column = -1;  // -1 = results stay in the order Spotify returned them
    bool ascending = true;
};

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
    HWND tab = nullptr;
    HWND listPl = nullptr;        // Playlists tab: playlists
    HWND listPlTracks = nullptr;  // Playlists tab: tracks of the opened playlist
    HWND backBtn = nullptr;
    HWND playAllBtn = nullptr;
    HWND appendBtn = nullptr;  // track views only
    WNDPROC oldEditProc = nullptr;

    std::vector<spotify::Track> tracks;
    std::wstring lastQuery;
    bool hasMore = false;

    int tabIndex = 0;                // 0 = Tracks, 1 = Playlists
    std::wstring tabQuery[2];        // search box text remembered per tab
    std::vector<spotify::PlaylistInfo> playlists;
    std::wstring plQuery;            // "" = own playlists
    bool plHasMore = false;
    int plOffset = 0;                // raw offset of the next playlists page
    bool plLoaded = false;           // the playlists tab has been filled at least once
    bool inPlaylist = false;         // a playlist is open
    spotify::PlaylistInfo openPl;
    std::vector<spotify::Track> plTracks;
    bool plTracksHasMore = false;
    int plTracksOffset = 0;
    bool playAllPending = false;     // "Play all" is fetching the remaining pages
    SortState sortTracks, sortPlaylists, sortPlTracks;  // set by clicking a column header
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

View currentView(const State& st) {
    if (st.tabIndex == 0) return View::Tracks;
    return st.inPlaylist ? View::PlaylistTracks : View::Playlists;
}

HWND activeList(const State& st) {
    switch (currentView(st)) {
        case View::Tracks: return st.list;
        case View::Playlists: return st.listPl;
        default: return st.listPlTracks;
    }
}

bool viewHasMore(const State& st) {
    switch (currentView(st)) {
        case View::Tracks: return st.hasMore;
        case View::Playlists: return st.plHasMore;
        default: return st.plTracksHasMore;
    }
}

void updateButtons(State& st) {
    const View view = currentView(st);
    EnableWindow(st.searchBtn, !st.busy);
    EnableWindow(st.moreBtn, !st.busy && viewHasMore(st));
    const bool selected = ListView_GetNextItem(activeList(st), -1, LVNI_SELECTED) >= 0;
    EnableWindow(st.playBtn, selected);
    EnableWindow(st.appendBtn, selected && view != View::Playlists);
    EnableWindow(st.playAllBtn, !st.busy && !st.plTracks.empty());
    EnableWindow(st.backBtn, TRUE);
    SetWindowTextW(st.playBtn, view == View::Playlists ? L"Open" : L"Play");
}

std::wstring trackCountText(int n) { return n >= 0 ? std::to_wstring(n) : std::wstring(); }

void layout(State& st) {
    RECT rc;
    GetClientRect(st.hwnd, &rc);
    const int m = scaled(st, 10), rowH = scaled(st, 24), btnW = scaled(st, 90), tabH = scaled(st, 28);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    const View view = currentView(st);

    MoveWindow(st.tab, m, m, w - 2 * m, tabH, TRUE);
    const int queryY = 2 * m + tabH;
    MoveWindow(st.searchBtn, w - m - btnW, queryY, btnW, rowH, TRUE);
    MoveWindow(st.queryEdit, m, queryY, w - 3 * m - btnW, rowH, TRUE);
    const int listY = queryY + rowH + m;
    const int bottomY = h - m - rowH;
    const int listH = std::max(scaled(st, 40), bottomY - m - listY);
    for (HWND l : {st.list, st.listPl, st.listPlTracks}) MoveWindow(l, m, listY, w - 2 * m, listH, TRUE);

    // Bottom row, right to left: Play/Open, [Play all], [Append to playlist], More results. Back sits on the left.
    int x = w - m - btnW;
    MoveWindow(st.playBtn, x, bottomY, btnW, rowH, TRUE);
    if (view == View::PlaylistTracks) {
        x -= m + btnW;
        MoveWindow(st.playAllBtn, x, bottomY, btnW, rowH, TRUE);
    }
    if (view != View::Playlists) {
        const int appendW = scaled(st, 130);
        x -= m + appendW;
        MoveWindow(st.appendBtn, x, bottomY, appendW, rowH, TRUE);
    }
    x -= m + btnW;
    MoveWindow(st.moreBtn, x, bottomY, btnW, rowH, TRUE);
    int statusX = m;
    if (view == View::PlaylistTracks) {
        MoveWindow(st.backBtn, m, bottomY, btnW, rowH, TRUE);
        statusX = 2 * m + btnW;
    }
    MoveWindow(st.status, statusX, bottomY + scaled(st, 4), std::max(scaled(st, 40), x - m - statusX), rowH, TRUE);

    // Title takes the slack; the other columns keep a fixed share.
    const int listW = w - 2 * m - GetSystemMetrics(SM_CXVSCROLL) - 4;
    const int timeW = scaled(st, 52), artistW = scaled(st, 150), albumW = scaled(st, 150);
    for (HWND l : {st.list, st.listPlTracks}) {
        ListView_SetColumnWidth(l, 0, std::max(scaled(st, 120), listW - timeW - artistW - albumW));
        ListView_SetColumnWidth(l, 1, artistW);
        ListView_SetColumnWidth(l, 2, albumW);
        ListView_SetColumnWidth(l, 3, timeW);
    }
    const int countW = scaled(st, 70), ownerW = scaled(st, 200);
    ListView_SetColumnWidth(st.listPl, 0, std::max(scaled(st, 120), listW - ownerW - countW));
    ListView_SetColumnWidth(st.listPl, 1, ownerW);
    ListView_SetColumnWidth(st.listPl, 2, countW);
}

// Shows the controls that belong to the current tab/view and hides the rest.
void updateVisibility(State& st) {
    const View view = currentView(st);
    ShowWindow(st.list, view == View::Tracks ? SW_SHOW : SW_HIDE);
    ShowWindow(st.listPl, view == View::Playlists ? SW_SHOW : SW_HIDE);
    ShowWindow(st.listPlTracks, view == View::PlaylistTracks ? SW_SHOW : SW_HIDE);
    ShowWindow(st.backBtn, view == View::PlaylistTracks ? SW_SHOW : SW_HIDE);
    ShowWindow(st.playAllBtn, view == View::PlaylistTracks ? SW_SHOW : SW_HIDE);
    ShowWindow(st.appendBtn, view != View::Playlists ? SW_SHOW : SW_HIDE);
    SendMessageW(st.queryEdit, EM_SETCUEBANNER, TRUE,
                 reinterpret_cast<LPARAM>(st.tabIndex == 0 ? L"Search Spotify tracks"
                                                           : L"Search public playlists (empty = your playlists)"));
    layout(st);
    updateButtons(st);
}

void applyFont(State& st) {
    if (st.font) DeleteObject(st.font);
    st.font = CreateFontW(-MulDiv(9, int(st.dpi), 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                          L"Segoe UI");
    for (HWND h : {st.queryEdit, st.searchBtn, st.list, st.moreBtn, st.playBtn, st.status, st.tab, st.listPl,
                   st.listPlTracks, st.backBtn, st.playAllBtn, st.appendBtn})
        if (h) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(st.font), TRUE);
}

void appendTrackRows(HWND list, const std::vector<spotify::Track>& tracks, size_t firstNew) {
    for (size_t i = firstNew; i < tracks.size(); ++i) {
        const spotify::Track& t = tracks[i];
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = int(i);
        item.pszText = const_cast<wchar_t*>(t.title.c_str());
        const int row = ListView_InsertItem(list, &item);
        ListView_SetItemText(list, row, 1, const_cast<wchar_t*>(t.artist.c_str()));
        ListView_SetItemText(list, row, 2, const_cast<wchar_t*>(t.album.c_str()));
        const std::wstring time = formatTime(t.durationMs);
        ListView_SetItemText(list, row, 3, const_cast<wchar_t*>(time.c_str()));
    }
}

void appendPlaylistRows(State& st, size_t firstNew) {
    for (size_t i = firstNew; i < st.playlists.size(); ++i) {
        const spotify::PlaylistInfo& p = st.playlists[i];
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = int(i);
        item.pszText = const_cast<wchar_t*>(p.name.c_str());
        const int row = ListView_InsertItem(st.listPl, &item);
        ListView_SetItemText(st.listPl, row, 1, const_cast<wchar_t*>(p.owner.c_str()));
        const std::wstring count = trackCountText(p.trackCount);
        ListView_SetItemText(st.listPl, row, 2, const_cast<wchar_t*>(count.c_str()));
    }
}

// ---- column sorting -------------------------------------------------------------------------------
// The vectors (st.tracks, st.playlists, st.plTracks) are what Play/Open/Play all use, so sorting reorders
// the vector and then rebuilds the rows: row N always stays tracks[N].

int compareText(const std::wstring& a, const std::wstring& b) {
    const int r = CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE, a.c_str(), int(a.size()), b.c_str(), int(b.size()));
    return r - CSTR_EQUAL;  // -1, 0, 1
}

int compareInt(long long a, long long b) { return a < b ? -1 : (a > b ? 1 : 0); }

void sortTrackVector(std::vector<spotify::Track>& tracks, const SortState& sort) {
    if (sort.column < 0) return;
    std::stable_sort(tracks.begin(), tracks.end(), [&](const spotify::Track& a, const spotify::Track& b) {
        int c = 0;
        switch (sort.column) {
            case 0: c = compareText(a.title, b.title); break;
            case 1: c = compareText(a.artist, b.artist); break;
            case 2: c = compareText(a.album, b.album); break;
            default: c = compareInt(a.durationMs, b.durationMs); break;
        }
        return sort.ascending ? c < 0 : c > 0;
    });
}

void sortPlaylistVector(std::vector<spotify::PlaylistInfo>& playlists, const SortState& sort) {
    if (sort.column < 0) return;
    std::stable_sort(playlists.begin(), playlists.end(),
                     [&](const spotify::PlaylistInfo& a, const spotify::PlaylistInfo& b) {
                         int c = 0;
                         switch (sort.column) {
                             case 0: c = compareText(a.name, b.name); break;
                             case 1: c = compareText(a.owner, b.owner); break;
                             default: c = compareInt(a.trackCount, b.trackCount); break;  // unknown (-1) first
                         }
                         return sort.ascending ? c < 0 : c > 0;
                     });
}

// Marks the sorted column in its header text (the common-controls arrows need a visual-styles manifest).
void updateColumnTitles(HWND list, const wchar_t* const* names, int count, const SortState& sort) {
    for (int i = 0; i < count; ++i) {
        std::wstring text = names[i];
        if (i == sort.column) text += sort.ascending ? L"  \u25B2" : L"  \u25BC";
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT;
        col.pszText = text.data();
        ListView_SetColumn(list, i, &col);
    }
}

void selectRow(HWND list, int row) {
    if (row < 0) return;
    ListView_SetItemState(list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(list, row, FALSE);
}

// Re-sorts all tracks and rebuilds the rows, keeping the selected track selected.
void resortTrackRows(HWND list, std::vector<spotify::Track>& tracks, const SortState& sort, size_t selectableCount) {
    const int sel = ListView_GetNextItem(list, -1, LVNI_SELECTED);
    std::wstring selectedUri;
    if (sel >= 0 && size_t(sel) < selectableCount && size_t(sel) < tracks.size()) selectedUri = tracks[size_t(sel)].uri;
    sortTrackVector(tracks, sort);
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(list);
    appendTrackRows(list, tracks, 0);
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    if (!selectedUri.empty())
        for (size_t i = 0; i < tracks.size(); ++i)
            if (tracks[i].uri == selectedUri) { selectRow(list, int(i)); break; }
}

// New rows arrived at the end of `tracks` (firstNew..): append them, or re-sort when a sort is active.
void addTrackRows(HWND list, std::vector<spotify::Track>& tracks, const SortState& sort, size_t firstNew) {
    if (sort.column < 0) appendTrackRows(list, tracks, firstNew);
    else resortTrackRows(list, tracks, sort, firstNew);
}

void resortPlaylistRows(State& st, size_t selectableCount) {
    const int sel = ListView_GetNextItem(st.listPl, -1, LVNI_SELECTED);
    std::wstring selectedId;
    if (sel >= 0 && size_t(sel) < selectableCount && size_t(sel) < st.playlists.size())
        selectedId = st.playlists[size_t(sel)].id;
    sortPlaylistVector(st.playlists, st.sortPlaylists);
    SendMessageW(st.listPl, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(st.listPl);
    appendPlaylistRows(st, 0);
    SendMessageW(st.listPl, WM_SETREDRAW, TRUE, 0);
    if (!selectedId.empty())
        for (size_t i = 0; i < st.playlists.size(); ++i)
            if (st.playlists[i].id == selectedId) { selectRow(st.listPl, int(i)); break; }
}

void addPlaylistRows(State& st, size_t firstNew) {
    if (st.sortPlaylists.column < 0) appendPlaylistRows(st, firstNew);
    else resortPlaylistRows(st, firstNew);
}

// Click on a column header: first click sorts ascending, clicking the same column again flips it.
void onColumnClick(State& st, UINT_PTR listId, int column) {
    SortState* sort = nullptr;
    if (listId == UINT_PTR(kIdList)) sort = &st.sortTracks;
    else if (listId == UINT_PTR(kIdListPlTracks)) sort = &st.sortPlTracks;
    else if (listId == UINT_PTR(kIdListPl)) sort = &st.sortPlaylists;
    if (!sort) return;
    if (sort->column == column) sort->ascending = !sort->ascending;
    else { sort->column = column; sort->ascending = true; }

    if (sort == &st.sortPlaylists) {
        resortPlaylistRows(st, st.playlists.size());
        updateColumnTitles(st.listPl, kPlaylistColumns, 3, *sort);
    } else if (sort == &st.sortTracks) {
        resortTrackRows(st.list, st.tracks, *sort, st.tracks.size());
        updateColumnTitles(st.list, kTrackColumns, 4, *sort);
    } else {
        resortTrackRows(st.listPlTracks, st.plTracks, *sort, st.plTracks.size());
        updateColumnTitles(st.listPlTracks, kTrackColumns, 4, *sort);
    }
}

void selectFirst(HWND list) {
    ListView_SetItemState(list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
}

std::wstring trimmed(std::wstring query) {
    while (!query.empty() && iswspace(query.back())) query.pop_back();
    size_t lead = 0;
    while (lead < query.size() && iswspace(query[lead])) ++lead;
    query.erase(0, lead);
    return query;
}

std::wstring queryText(const State& st) {
    wchar_t buf[512] = {};
    GetWindowTextW(st.queryEdit, buf, 512);
    return trimmed(buf);
}

void runSearch(State& st, bool more);
void loadPlaylistTracks(State& st, bool more);

void runTrackSearch(State& st, bool more) {
    if (st.busy || !st.callbacks.search) return;
    const std::wstring query = more ? st.lastQuery : queryText(st);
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
            addTrackRows(cur->list, cur->tracks, cur->sortTracks, first);
            if (cur->tracks.empty()) setStatus(*cur, L"No tracks found.");
            else setStatus(*cur, std::to_wstring(cur->tracks.size()) + L" tracks. Double-click to play.");
            if (!more && !cur->tracks.empty()) selectFirst(cur->list);
        }
        updateButtons(*cur);
    });
}

void runPlaylistSearch(State& st, bool more) {
    if (st.busy || !st.callbacks.playlists) return;
    const std::wstring query = more ? st.plQuery : queryText(st);
    if (!more) {
        st.playlists.clear();
        ListView_DeleteAllItems(st.listPl);
        st.plHasMore = false;
        st.plOffset = 0;
        st.plQuery = query;
    }
    st.plLoaded = true;
    st.busy = true;
    const unsigned serial = st.serial = ++g_nextSerial;
    setStatus(st, query.empty() ? L"Loading your playlists..." : L"Searching playlists...");
    updateButtons(st);

    st.callbacks.playlists(query, st.plOffset, [serial, more](SpotifySearchWindow::PlaylistsResult result) {
        State* cur = g_state.get();
        if (!cur || cur->serial != serial) return;
        cur->busy = false;
        if (!result.ok) {
            setStatus(*cur, result.error.empty() ? L"Could not load playlists." : result.error);
        } else {
            const size_t first = cur->playlists.size();
            cur->playlists.insert(cur->playlists.end(), result.playlists.begin(), result.playlists.end());
            cur->plHasMore = result.hasMore;
            cur->plOffset += result.consumed;
            addPlaylistRows(*cur, first);
            const wchar_t* what = cur->plQuery.empty() ? L" of your playlists. " : L" playlists found. ";
            if (cur->playlists.empty())
                setStatus(*cur, cur->plQuery.empty() ? L"You have no playlists." : L"No playlists found.");
            else
                setStatus(*cur, std::to_wstring(cur->playlists.size()) + what + L"Double-click to open.");
            if (!more && !cur->playlists.empty()) selectFirst(cur->listPl);
        }
        updateButtons(*cur);
    });
}

// Loads one page of the open playlist. With playAllPending set it keeps going until the whole
// playlist is in and then hands it to the player.
void loadPlaylistTracks(State& st, bool more) {
    if (st.busy || !st.callbacks.playlistTracks || !st.inPlaylist) return;
    if (!more) {
        st.plTracks.clear();
        ListView_DeleteAllItems(st.listPlTracks);
        st.plTracksHasMore = false;
        st.plTracksOffset = 0;
    }
    st.busy = true;
    const unsigned serial = st.serial = ++g_nextSerial;
    setStatus(st, L"Loading playlist...");
    updateButtons(st);

    st.callbacks.playlistTracks(st.openPl.id, st.plTracksOffset, [serial](SpotifySearchWindow::SearchResult result) {
        State* cur = g_state.get();
        if (!cur || cur->serial != serial) return;  // closed, or the user went back / opened another playlist
        cur->busy = false;
        if (!result.ok) {
            cur->playAllPending = false;
            setStatus(*cur, result.error.empty() ? L"Could not load the playlist." : result.error);
            updateButtons(*cur);
            return;
        }
        const size_t first = cur->plTracks.size();
        cur->plTracks.insert(cur->plTracks.end(), result.tracks.begin(), result.tracks.end());
        cur->plTracksHasMore = result.hasMore;
        cur->plTracksOffset += result.consumed;
        addTrackRows(cur->listPlTracks, cur->plTracks, cur->sortPlTracks, first);
        if (first == 0 && !cur->plTracks.empty()) selectFirst(cur->listPlTracks);
        if (cur->plTracks.empty() && !cur->plTracksHasMore)
            setStatus(*cur, L"No playable tracks in this playlist.");
        else
            setStatus(*cur, std::to_wstring(cur->plTracks.size()) + L" tracks. Double-click to play.");
        if (result.consumed == 0) cur->plTracksHasMore = false;  // never loop on an empty page

        if (cur->playAllPending) {
            if (cur->plTracksHasMore && cur->plTracks.size() < kPlayAllLimit) {
                loadPlaylistTracks(*cur, true);
                return;
            }
            cur->playAllPending = false;
            if (!cur->plTracks.empty() && cur->callbacks.playAll) cur->callbacks.playAll(cur->plTracks);
        }
        updateButtons(*cur);
    });
}

void openSelectedPlaylist(State& st) {
    const int sel = ListView_GetNextItem(st.listPl, -1, LVNI_SELECTED);
    if (st.busy || sel < 0 || size_t(sel) >= st.playlists.size()) return;
    st.openPl = st.playlists[size_t(sel)];
    st.inPlaylist = true;
    st.playAllPending = false;
    updateVisibility(st);
    loadPlaylistTracks(st, false);
}

void closePlaylist(State& st) {
    st.inPlaylist = false;
    st.playAllPending = false;
    st.busy = false;
    st.serial = ++g_nextSerial;  // drop an answer that is still on its way
    updateVisibility(st);
    SetFocus(st.listPl);
    if (st.playlists.empty())
        setStatus(st, st.plQuery.empty() ? L"You have no playlists." : L"No playlists found.");
    else
        setStatus(st, std::to_wstring(st.playlists.size()) + L" playlists. Double-click to open.");
}

void playAllOpen(State& st) {
    if (st.busy || !st.inPlaylist || st.plTracks.empty()) return;
    if (st.plTracksHasMore) {
        st.playAllPending = true;
        loadPlaylistTracks(st, true);
    } else if (st.callbacks.playAll) {
        st.callbacks.playAll(st.plTracks);
    }
}

// Search button / Enter: searches in the current tab; More results continues the current view.
void runSearch(State& st, bool more) {
    switch (currentView(st)) {
        case View::Tracks: runTrackSearch(st, more); break;
        case View::Playlists: runPlaylistSearch(st, more); break;
        case View::PlaylistTracks:
            if (more) {
                loadPlaylistTracks(st, true);
            } else if (!st.busy) {  // a new search leaves the open playlist
                st.inPlaylist = false;
                updateVisibility(st);
                runPlaylistSearch(st, false);
            }
            break;
    }
}

// The selected track of the current view; nullptr if there is none (or the view lists playlists).
const spotify::Track* selectedTrack(const State& st) {
    const View view = currentView(st);
    if (view == View::Playlists) return nullptr;
    const std::vector<spotify::Track>& tracks = view == View::Tracks ? st.tracks : st.plTracks;
    const int sel = ListView_GetNextItem(activeList(st), -1, LVNI_SELECTED);
    return sel >= 0 && size_t(sel) < tracks.size() ? &tracks[size_t(sel)] : nullptr;
}

void playSelected(State& st) {
    if (currentView(st) == View::Playlists) { openSelectedPlaylist(st); return; }
    const spotify::Track* track = selectedTrack(st);
    if (track && st.callbacks.play) st.callbacks.play(*track);
}

void appendSelected(State& st) {
    const spotify::Track* track = selectedTrack(st);
    if (!track || !st.callbacks.append) return;
    st.callbacks.append(*track);
    setStatus(st, L"Added: " + track->title);
}

void switchTab(State& st, int index) {
    if (index == st.tabIndex) return;
    st.tabQuery[st.tabIndex] = [&] { wchar_t buf[512] = {}; GetWindowTextW(st.queryEdit, buf, 512); return std::wstring(buf); }();
    st.tabIndex = index;
    SetWindowTextW(st.queryEdit, st.tabQuery[index].c_str());
    updateVisibility(st);
    const View view = currentView(st);
    if (view == View::Playlists) {
        if (!st.plLoaded) {
            SetWindowTextW(st.queryEdit, L"");  // first visit: show your own playlists
            runPlaylistSearch(st, false);
        } else {
            setStatus(st, st.playlists.empty() ? L"No playlists." : std::to_wstring(st.playlists.size()) + L" playlists. Double-click to open.");
        }
    } else if (view == View::PlaylistTracks) {
        setStatus(st, std::to_wstring(st.plTracks.size()) + L" tracks. Double-click to play.");
    } else {
        setStatus(st, st.tracks.empty() ? L"Type a song, artist or album and press Enter."
                                        : std::to_wstring(st.tracks.size()) + L" tracks. Double-click to play.");
    }
    SetFocus(st.queryEdit);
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

            INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES};
            InitCommonControlsEx(&icc);

            st->tab = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS, 0, 0,
                                      10, 10, h, reinterpret_cast<HMENU>(INT_PTR(kIdTab)), hi, nullptr);
            for (int i = 0; i < 2; ++i) {
                TCITEMW ti{};
                ti.mask = TCIF_TEXT;
                ti.pszText = const_cast<wchar_t*>(i == 0 ? L"Tracks" : L"Playlists");
                TabCtrl_InsertItem(st->tab, i, &ti);
            }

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
            const wchar_t* const* titles = kTrackColumns;
            for (int i = 0; i < 4; ++i) {
                LVCOLUMNW col{};
                col.mask = LVCF_TEXT | LVCF_WIDTH;
                col.pszText = const_cast<wchar_t*>(titles[i]);
                col.cx = 100;
                ListView_InsertColumn(st->list, i, &col);
            }
            auto makeList = [&](int id, const wchar_t* const* names, int n, bool visible) {
                HWND l = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                                         WS_CHILD | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS |
                                             (visible ? WS_VISIBLE : 0),
                                         0, 0, 10, 10, h, reinterpret_cast<HMENU>(INT_PTR(id)), hi, nullptr);
                ListView_SetExtendedListViewStyle(l, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
                for (int i = 0; i < n; ++i) {
                    LVCOLUMNW col{};
                    col.mask = LVCF_TEXT | LVCF_WIDTH;
                    col.pszText = const_cast<wchar_t*>(names[i]);
                    col.cx = 100;
                    ListView_InsertColumn(l, i, &col);
                }
                return l;
            };
            const wchar_t* const* plTitles = kPlaylistColumns;
            st->listPl = makeList(kIdListPl, plTitles, 3, false);
            st->listPlTracks = makeList(kIdListPlTracks, titles, 4, false);
            st->backBtn = CreateWindowExW(0, L"BUTTON", L"< Back", WS_CHILD | WS_TABSTOP, 0, 0, 10, 10, h,
                                          reinterpret_cast<HMENU>(INT_PTR(kIdBackBtn)), hi, nullptr);
            st->playAllBtn = CreateWindowExW(0, L"BUTTON", L"Play all", WS_CHILD | WS_TABSTOP, 0, 0, 10, 10, h,
                                             reinterpret_cast<HMENU>(INT_PTR(kIdPlayAllBtn)), hi, nullptr);
            st->moreBtn = CreateWindowExW(0, L"BUTTON", L"More results", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED,
                                          0, 0, 10, 10, h, reinterpret_cast<HMENU>(INT_PTR(kIdMoreBtn)), hi, nullptr);
            st->appendBtn = CreateWindowExW(0, L"BUTTON", L"Append to playlist",
                                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED, 0, 0, 10, 10, h,
                                            reinterpret_cast<HMENU>(INT_PTR(kIdAppendBtn)), hi, nullptr);
            st->playBtn = CreateWindowExW(0, L"BUTTON", L"Play", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED, 0, 0,
                                          10, 10, h, reinterpret_cast<HMENU>(INT_PTR(kIdPlayBtn)), hi, nullptr);
            st->status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS, 0, 0, 10, 10, h,
                                         reinterpret_cast<HMENU>(INT_PTR(kIdStatus)), hi, nullptr);
            applyFont(*st);
            updateVisibility(*st);
            setStatus(*st, L"Type a song, artist or album and press Enter.");
            SetFocus(st->queryEdit);
            return 0;
        }
        case WM_SIZE:
            if (st && st->list && st->tab) layout(*st);
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(l);
            const UINT dpi = st ? st->dpi : 96;
            mmi->ptMinTrackSize.x = MulDiv(640, int(dpi), 96);
            mmi->ptMinTrackSize.y = MulDiv(300, int(dpi), 96);
            return 0;
        }
        case WM_COMMAND: {
            if (!st) break;
            const int id = LOWORD(w), code = HIWORD(w);
            if (id == kIdSearchBtn && code == BN_CLICKED) runSearch(*st, false);
            else if (id == kIdMoreBtn && code == BN_CLICKED) runSearch(*st, true);
            else if (id == kIdPlayBtn && code == BN_CLICKED) playSelected(*st);
            else if (id == kIdBackBtn && code == BN_CLICKED) closePlaylist(*st);
            else if (id == kIdPlayAllBtn && code == BN_CLICKED) playAllOpen(*st);
            else if (id == kIdAppendBtn && code == BN_CLICKED) appendSelected(*st);
            return 0;
        }
        case WM_NOTIFY: {
            if (!st) break;
            const auto* hdr = reinterpret_cast<const NMHDR*>(l);
            if (hdr->idFrom == UINT_PTR(kIdTab)) {
                if (hdr->code == TCN_SELCHANGING) return st->busy ? TRUE : FALSE;  // no tab switch mid-request
                if (hdr->code == TCN_SELCHANGE) switchTab(*st, TabCtrl_GetCurSel(st->tab));
                return 0;
            }
            if (hdr->idFrom != UINT_PTR(kIdList) && hdr->idFrom != UINT_PTR(kIdListPl) &&
                hdr->idFrom != UINT_PTR(kIdListPlTracks))
                break;
            if (hdr->code == LVN_COLUMNCLICK)
                onColumnClick(*st, hdr->idFrom, reinterpret_cast<const NMLISTVIEW*>(l)->iSubItem);
            else if (hdr->code == LVN_ITEMCHANGED) updateButtons(*st);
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
    RECT rc{0, 0, MulDiv(780, int(dpi), 96), MulDiv(440, int(dpi), 96)};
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
