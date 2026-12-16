#include "ui/LibraryWindow.h"

#include <objbase.h>
#include <commctrl.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <cwctype>
#include <memory>

#include "library/Utf.h"
#include "ui/FolderPicker.h"

namespace {

constexpr wchar_t kClassName[] = L"WnampLibraryWindow";

constexpr int kIdClear = 1;
constexpr int kIdSearch = 2;
constexpr int kIdMenu = 3;
constexpr int kIdTree = 4;
constexpr int kIdStatus = 5;
constexpr UINT_PTR kSearchTimer = 1;
constexpr UINT kSearchDelayMs = 250;
constexpr int kExpandAllLimit = 300;  // a search with at most this many hits opens every artist/album
constexpr UINT WM_APP_TOGGLE = WM_APP + 1;  // posted by a single click: lParam = HTREEITEM to expand/collapse
constexpr ULONGLONG kDblClickGuardMs = 150;

struct Node {
    enum class Type { Header, Artist, Album, Song } type = Type::Header;
    std::string artistKey, albumKey;
    bool loaded = false;  // children were created (artists and albums load them when first expanded)
    std::wstring path;    // songs
};

struct State {
    HWND hwnd = nullptr, clearBtn = nullptr, search = nullptr, menuBtn = nullptr, tree = nullptr, status = nullptr;
    HFONT font = nullptr, symbolFont = nullptr;
    HBRUSH bgBrush = nullptr;
    HIMAGELIST blankIcons = nullptr;  // one transparent icon: reserves room left of each name for the +/- box
    int iconW = 0;
    UINT dpi = 96;

    library::Library* lib = nullptr;
    LibraryWindow::Callbacks callbacks;
    LibraryWindow::Colors colors;

    std::vector<Node> nodes;  // TreeView items carry an index into this vector as lParam
    std::string filter;       // the applied search text (UTF-8, trimmed)
    int shownSongs = 0;       // songs matching the filter, as of the last rebuild
    int64_t builtCount = -1;  // library size at the last rebuild
    bool scanning = false;
    int scanned = 0;
    std::wstring flash;       // one-off status message ("Added 12 songs ...")
    ULONGLONG lastDblClk = 0; // tick of the last double-click (a click right after it must not toggle)
};

std::unique_ptr<State> g_state;

int scaled(const State& st, int v) { return MulDiv(v, int(st.dpi), 96); }

std::wstring trimmed(std::wstring s) {
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    size_t lead = 0;
    while (lead < s.size() && iswspace(s[lead])) ++lead;
    return s.substr(lead);
}

std::wstring editText(HWND edit) {
    wchar_t buf[512] = {};
    GetWindowTextW(edit, buf, 512);
    return trimmed(buf);
}

// Letter shown in the group header: first letter of the sort key, '#' for digits and symbols.
wchar_t headerLetter(const std::string& sortKey) {
    const std::wstring w = library::fromUtf8(sortKey.substr(0, 4));
    const wchar_t c = w.empty() ? L'#' : w[0];
    return iswalpha(c) ? static_cast<wchar_t>(towupper(c)) : L'#';
}

HTREEITEM insertNode(State& st, HTREEITEM parent, const std::wstring& label, Node node, bool hasChildren,
                     bool bold = false) {
    st.nodes.push_back(std::move(node));
    TVINSERTSTRUCTW is{};
    is.hParent = parent;
    is.hInsertAfter = TVI_LAST;
    // Every item gets the same blank icon so all names line up; the +/- box of artists/albums is drawn on it.
    is.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN | TVIF_STATE | TVIF_IMAGE | TVIF_SELECTEDIMAGE;
    is.item.iImage = 0;
    is.item.iSelectedImage = 0;
    is.item.pszText = const_cast<wchar_t*>(label.c_str());
    is.item.lParam = static_cast<LPARAM>(st.nodes.size() - 1);
    is.item.cChildren = hasChildren ? 1 : 0;
    is.item.state = bold ? TVIS_BOLD : 0;
    is.item.stateMask = TVIS_BOLD;
    return TreeView_InsertItem(st.tree, &is);
}

bool nodeOf(State& st, HTREEITEM item, size_t& index) {
    if (!item) return false;
    TVITEMW tv{};
    tv.mask = TVIF_PARAM;
    tv.hItem = item;
    if (!TreeView_GetItem(st.tree, &tv)) return false;
    index = static_cast<size_t>(tv.lParam);
    return index < st.nodes.size();
}

// Classic Winamp/Explorer-style [+] / [-] box, drawn over the blank icon to the left of an artist/album name,
// in the skin's text colour so it is visible on any skin.
void drawExpandBox(State& st, const NMTVCUSTOMDRAW* cd) {
    const size_t idx = static_cast<size_t>(cd->nmcd.lItemlParam);
    if (idx >= st.nodes.size()) return;
    const Node& n = st.nodes[idx];
    if (n.type != Node::Type::Artist && n.type != Node::Type::Album) return;
    HTREEITEM item = reinterpret_cast<HTREEITEM>(cd->nmcd.dwItemSpec);
    if (n.loaded && !TreeView_GetChild(st.tree, item)) return;  // nothing inside: no box
    const bool expanded = (TreeView_GetItemState(st.tree, item, TVIS_EXPANDED) & TVIS_EXPANDED) != 0;

    RECT tr;
    if (!TreeView_GetItemRect(st.tree, item, &tr, TRUE)) return;  // text part of the row
    const int bs = scaled(st, 9) | 1;                             // odd size: the +/- lines sit in the middle
    const int left = tr.left - st.iconW / 2 - bs / 2 - scaled(st, 2);
    const int top = (tr.top + tr.bottom - bs) / 2;
    HDC dc = cd->nmcd.hdc;
    HPEN pen = CreatePen(PS_SOLID, 1, st.colors.text);
    HBRUSH fill = CreateSolidBrush(st.colors.background);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HGDIOBJ oldBrush = SelectObject(dc, fill);
    Rectangle(dc, left, top, left + bs, top + bs);
    const int mid = bs / 2, inset = scaled(st, 2);
    MoveToEx(dc, left + inset, top + mid, nullptr);
    LineTo(dc, left + bs - inset, top + mid);  // the "-"
    if (!expanded) {                           // plus the vertical stroke for "+"
        MoveToEx(dc, left + mid, top + inset, nullptr);
        LineTo(dc, left + mid, top + bs - inset);
    }
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(fill);
    DeleteObject(pen);
}

// Creates the children of an artist (albums) or album (songs) the first time it is expanded.
void populate(State& st, HTREEITEM item, size_t idx) {
    if (st.nodes[idx].loaded) return;
    st.nodes[idx].loaded = true;
    const Node::Type type = st.nodes[idx].type;
    const std::string artistKey = st.nodes[idx].artistKey;
    const std::string albumKey = st.nodes[idx].albumKey;
    library::LibraryDb& db = st.lib->db();

    if (type == Node::Type::Artist) {
        for (const library::AlbumRow& a : db.albums(artistKey, st.filter)) {
            Node n;
            n.type = Node::Type::Album;
            n.artistKey = artistKey;
            n.albumKey = a.key;
            std::wstring label = a.name.empty() ? L"Unknown album" : library::fromUtf8(a.name);
            if (a.year > 0) label += L" (" + std::to_wstring(a.year) + L")";
            insertNode(st, item, label, std::move(n), true);
        }
    } else if (type == Node::Type::Album) {
        for (const library::SongRow& s : db.songs(artistKey, &albumKey, st.filter)) {
            Node n;
            n.type = Node::Type::Song;
            n.artistKey = artistKey;
            n.albumKey = albumKey;
            n.path = library::fromUtf8(s.path);
            std::wstring label = library::fromUtf8(s.title);
            if (s.track > 0) label = std::to_wstring(s.track) + L". " + label;
            insertNode(st, item, label, std::move(n), false);
        }
    }
    if (!TreeView_GetChild(st.tree, item)) {  // nothing to show: drop the expand button
        TVITEMW tv{};
        tv.mask = TVIF_CHILDREN;
        tv.hItem = item;
        tv.cChildren = 0;
        TreeView_SetItem(st.tree, &tv);
    }
}

void expandRecursive(State& st, HTREEITEM item) {
    TreeView_Expand(st.tree, item, TVE_EXPAND);  // sends TVN_ITEMEXPANDING, which populates
    for (HTREEITEM c = TreeView_GetChild(st.tree, item); c; c = TreeView_GetNextSibling(st.tree, c))
        expandRecursive(st, c);
}

void updateStatus(State& st) {
    std::wstring text;
    if (!st.flash.empty()) {
        text = st.flash;
    } else if (!st.lib->ok()) {
        text = L"Library unavailable: " + st.lib->error();
    } else if (st.lib->directories().empty()) {
        text = L"No music folders yet. Use the gear button > Add music folder...";
    } else if (st.scanning) {
        text = L"Scanning... " + std::to_wstring(st.scanned) + L" files checked, " + std::to_wstring(st.shownSongs) +
               L" songs";
    } else if (!st.filter.empty()) {
        text = std::to_wstring(st.shownSongs) + L" songs found. Click to expand, double-click to add/play.";
    } else {
        text = std::to_wstring(st.shownSongs) + L" songs. Click to expand, double-click to add/play.";
    }
    SetWindowTextW(st.status, text.c_str());
}

// Rebuilds the tree from the database using the current filter.
void rebuild(State& st) {
    st.flash.clear();
    SendMessageW(st.tree, WM_SETREDRAW, FALSE, 0);
    TreeView_DeleteAllItems(st.tree);
    st.nodes.clear();

    int total = 0;
    if (st.lib->ok()) {
        wchar_t lastLetter = 0;
        for (const library::ArtistRow& a : st.lib->db().artists(st.filter)) {
            total += a.songs;
            const wchar_t letter = headerLetter(a.sortKey);
            if (letter != lastLetter) {
                lastLetter = letter;
                Node header;
                header.type = Node::Type::Header;
                insertNode(st, TVI_ROOT, std::wstring(1, letter), std::move(header), false, true);
            }
            Node n;
            n.type = Node::Type::Artist;
            n.artistKey = a.key;
            insertNode(st, TVI_ROOT, library::fromUtf8(a.name), std::move(n), true);
        }
        st.builtCount = st.lib->db().songCount();
    }
    st.shownSongs = total;

    if (!st.filter.empty() && total > 0 && total <= kExpandAllLimit)
        for (HTREEITEM it = TreeView_GetRoot(st.tree); it; it = TreeView_GetNextSibling(st.tree, it))
            expandRecursive(st, it);

    SendMessageW(st.tree, WM_SETREDRAW, TRUE, 0);
    if (HTREEITEM first = TreeView_GetRoot(st.tree)) TreeView_EnsureVisible(st.tree, first);
    InvalidateRect(st.tree, nullptr, TRUE);
    updateStatus(st);
}

void applyFilterNow(State& st) {
    KillTimer(st.hwnd, kSearchTimer);
    const std::string wanted = library::toUtf8(editText(st.search));
    if (wanted == st.filter && st.builtCount >= 0) return;
    st.filter = wanted;
    rebuild(st);
}

std::vector<std::wstring> collectPaths(State& st, size_t idx) {
    std::vector<std::wstring> out;
    const Node n = st.nodes[idx];
    library::LibraryDb& db = st.lib->db();
    switch (n.type) {
        case Node::Type::Song: out.push_back(n.path); break;
        case Node::Type::Album:
            for (const auto& s : db.songs(n.artistKey, &n.albumKey, st.filter)) out.push_back(library::fromUtf8(s.path));
            break;
        case Node::Type::Artist:
            for (const auto& s : db.songs(n.artistKey, nullptr, st.filter)) out.push_back(library::fromUtf8(s.path));
            break;
        default: break;
    }
    return out;
}

void addItem(State& st, HTREEITEM item) {
    size_t idx = 0;
    if (!nodeOf(st, item, idx)) return;
    const std::vector<std::wstring> paths = collectPaths(st, idx);
    if (paths.empty() || !st.callbacks.addToPlaylist) return;
    st.callbacks.addToPlaylist(paths);
    st.flash = paths.size() == 1 ? L"Added 1 song to the playlist."
                                 : L"Added " + std::to_wstring(paths.size()) + L" songs to the playlist.";
    updateStatus(st);
}

bool sameDir(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), int(a.size()), b.c_str(), int(b.size()), TRUE) == CSTR_EQUAL;
}

void changeDirectories(State& st, const std::vector<std::wstring>& dirs) {
    if (st.callbacks.directoriesChanged) st.callbacks.directoriesChanged(dirs);  // persists + applies + rescans
    else st.lib->setDirectories(dirs);
    rebuild(st);
}

void showGearMenu(State& st) {
    constexpr UINT kAdd = 1, kRescan = 2, kRemoveBase = 100;
    std::vector<std::wstring> dirs = st.lib->directories();
    HMENU menu = CreatePopupMenu();
    HMENU removeMenu = CreatePopupMenu();
    if (!menu || !removeMenu) return;
    AppendMenuW(menu, MF_STRING, kAdd, L"Add music folder...");
    for (size_t i = 0; i < dirs.size(); ++i) AppendMenuW(removeMenu, MF_STRING, kRemoveBase + UINT(i), dirs[i].c_str());
    AppendMenuW(menu, MF_POPUP | (dirs.empty() ? MF_GRAYED : 0), reinterpret_cast<UINT_PTR>(removeMenu),
                L"Remove music folder");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (dirs.empty() ? MF_GRAYED : 0), kRescan, L"Rescan library");

    RECT rc;
    GetWindowRect(st.menuBtn, &rc);
    const UINT cmd = UINT(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_TOPALIGN, rc.right, rc.bottom, 0,
                                         st.hwnd, nullptr));
    DestroyMenu(menu);  // also destroys the submenu
    if (cmd == kAdd) {
        const std::wstring dir = pickFolderDialog(st.hwnd, L"Add a music folder to the library");
        if (!dir.empty() && std::none_of(dirs.begin(), dirs.end(), [&](const std::wstring& d) { return sameDir(d, dir); })) {
            dirs.push_back(dir);
            changeDirectories(st, dirs);
        }
    } else if (cmd == kRescan) {
        st.lib->rescan();
    } else if (cmd >= kRemoveBase && cmd - kRemoveBase < dirs.size()) {
        dirs.erase(dirs.begin() + (cmd - kRemoveBase));
        changeDirectories(st, dirs);
    }
}

void layout(State& st) {
    RECT rc;
    GetClientRect(st.hwnd, &rc);
    const int w = rc.right, h = rc.bottom;
    const int m = scaled(st, 6), rowH = scaled(st, 26), statusH = scaled(st, 20);
    MoveWindow(st.clearBtn, m, m, rowH, rowH, TRUE);
    MoveWindow(st.menuBtn, w - m - rowH, m, rowH, rowH, TRUE);
    MoveWindow(st.search, m + rowH + m, m, std::max(scaled(st, 40), w - 2 * rowH - 4 * m), rowH, TRUE);
    const int treeY = 2 * m + rowH;
    MoveWindow(st.tree, 0, treeY, w, std::max(scaled(st, 40), h - treeY - statusH), TRUE);
    MoveWindow(st.status, m, h - statusH + scaled(st, 2), w - 2 * m, statusH - scaled(st, 2), TRUE);
}

void applyFonts(State& st) {
    if (st.font) DeleteObject(st.font);
    if (st.symbolFont) DeleteObject(st.symbolFont);
    st.font = CreateFontW(-MulDiv(9, int(st.dpi), 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                          L"Segoe UI");
    st.symbolFont = CreateFontW(-MulDiv(11, int(st.dpi), 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI Symbol");
    for (HWND h : {st.search, st.tree, st.status}) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(st.font), TRUE);
    TreeView_SetItemHeight(st.tree, scaled(st, 20));

    // Blank (fully transparent) icon that reserves the room for the +/- box.
    st.iconW = scaled(st, 14);
    const int iconH = scaled(st, 16);
    HIMAGELIST icons = ImageList_Create(st.iconW, iconH, ILC_COLOR32, 1, 0);
    if (icons) {
        HBITMAP blank = CreateBitmap(st.iconW, iconH, 1, 32, nullptr);  // zero-filled: alpha 0
        ImageList_Add(icons, blank, nullptr);
        DeleteObject(blank);
        TreeView_SetImageList(st.tree, icons, TVSIL_NORMAL);
        if (st.blankIcons) ImageList_Destroy(st.blankIcons);
        st.blankIcons = icons;
    }
}

COLORREF mix(COLORREF a, COLORREF b, int percentB) {
    auto ch = [&](int x, int y) { return BYTE((x * (100 - percentB) + y * percentB) / 100); };
    return RGB(ch(GetRValue(a), GetRValue(b)), ch(GetGValue(a), GetGValue(b)), ch(GetBValue(a), GetBValue(b)));
}

// Down arrow / Enter in the search box move to the tree, like Strawberry.
LRESULT CALLBACK SearchSubclass(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (g_state) {
        if (m == WM_KEYDOWN && (w == VK_DOWN || w == VK_RETURN)) {
            applyFilterNow(*g_state);
            SetFocus(g_state->tree);
            if (!TreeView_GetSelection(g_state->tree))
                if (HTREEITEM first = TreeView_GetRoot(g_state->tree)) TreeView_SelectItem(g_state->tree, first);
            return 0;
        }
        if (m == WM_CHAR && w == VK_RETURN) return 0;  // no beep
    }
    return DefSubclassProc(h, m, w, l);
}

LRESULT onNotify(State& st, NMHDR* nm) {
    if (nm->idFrom != kIdTree) return 0;
    switch (nm->code) {
        case TVN_ITEMEXPANDING: {
            auto* tv = reinterpret_cast<NMTREEVIEW*>(nm);
            if (tv->action == TVE_EXPAND) {
                const size_t idx = static_cast<size_t>(tv->itemNew.lParam);
                if (idx < st.nodes.size()) populate(st, tv->itemNew.hItem, idx);
            }
            return FALSE;  // allow
        }
        case NM_CUSTOMDRAW: {
            auto* cd = reinterpret_cast<NMTVCUSTOMDRAW*>(nm);
            switch (cd->nmcd.dwDrawStage) {
                case CDDS_PREPAINT: return CDRF_NOTIFYITEMDRAW;
                case CDDS_ITEMPREPAINT: return CDRF_NOTIFYPOSTPAINT;
                case CDDS_ITEMPOSTPAINT: drawExpandBox(st, cd); return CDRF_DODEFAULT;
                default: return CDRF_DODEFAULT;
            }
        }
        case NM_CLICK: {
            // Single click on an artist/album toggles it (the tree has no buttons of its own). Done through
            // a posted message so the tree finishes its own click handling (selection) first.
            if (GetTickCount64() - st.lastDblClk < kDblClickGuardMs) return 0;
            const DWORD pos = GetMessagePos();
            POINT pt{GET_X_LPARAM(pos), GET_Y_LPARAM(pos)};
            ScreenToClient(st.tree, &pt);
            TVHITTESTINFO ht{};
            ht.pt = pt;
            HTREEITEM item = TreeView_HitTest(st.tree, &ht);
            size_t idx = 0;
            if (item && (ht.flags & (TVHT_ONITEM | TVHT_ONITEMRIGHT)) && nodeOf(st, item, idx) &&
                (st.nodes[idx].type == Node::Type::Artist || st.nodes[idx].type == Node::Type::Album))
                PostMessageW(st.hwnd, WM_APP_TOGGLE, 0, reinterpret_cast<LPARAM>(item));
            return 0;
        }
        case NM_DBLCLK: {
            st.lastDblClk = GetTickCount64();
            const DWORD pos = GetMessagePos();
            POINT pt{GET_X_LPARAM(pos), GET_Y_LPARAM(pos)};
            ScreenToClient(st.tree, &pt);
            TVHITTESTINFO ht{};
            ht.pt = pt;
            if (HTREEITEM item = TreeView_HitTest(st.tree, &ht)) {
                if (ht.flags & (TVHT_ONITEM | TVHT_ONITEMRIGHT)) {
                    addItem(st, item);
                    return TRUE;  // no expand/collapse on double-click
                }
            }
            return FALSE;
        }
        case TVN_KEYDOWN: {
            auto* kd = reinterpret_cast<NMTVKEYDOWN*>(nm);
            if (kd->wVKey == VK_RETURN) {
                addItem(st, TreeView_GetSelection(st.tree));
                return TRUE;
            }
            return FALSE;
        }
        case NM_RCLICK: {
            const DWORD pos = GetMessagePos();
            POINT screen{GET_X_LPARAM(pos), GET_Y_LPARAM(pos)};
            POINT pt = screen;
            ScreenToClient(st.tree, &pt);
            TVHITTESTINFO ht{};
            ht.pt = pt;
            HTREEITEM item = TreeView_HitTest(st.tree, &ht);
            size_t idx = 0;
            if (item && (ht.flags & TVHT_ONITEM) && nodeOf(st, item, idx) && st.nodes[idx].type != Node::Type::Header) {
                TreeView_SelectItem(st.tree, item);
                HMENU menu = CreatePopupMenu();
                AppendMenuW(menu, MF_STRING, 1, L"Add to playlist");
                const UINT cmd = UINT(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, screen.x,
                                                     screen.y, 0, st.hwnd, nullptr));
                DestroyMenu(menu);
                if (cmd == 1) addItem(st, item);
            }
            return TRUE;
        }
        default: return 0;
    }
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    State* st = g_state.get();
    if (!st || st->hwnd != h) return DefWindowProcW(h, m, w, l);  // before creation finished / after WM_DESTROY
    switch (m) {
        case WM_SIZE:
            layout(*st);
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(l);
            mm->ptMinTrackSize.x = scaled(*st, 260);
            mm->ptMinTrackSize.y = scaled(*st, 240);
            return 0;
        }
        case WM_COMMAND:
            switch (LOWORD(w)) {
                case kIdClear:
                    SetWindowTextW(st->search, L"");
                    applyFilterNow(*st);
                    SetFocus(st->search);
                    return 0;
                case kIdMenu: showGearMenu(*st); return 0;
                case kIdSearch:
                    if (HIWORD(w) == EN_CHANGE) SetTimer(h, kSearchTimer, kSearchDelayMs, nullptr);
                    return 0;
            }
            break;
        case WM_TIMER:
            if (w == kSearchTimer) {
                applyFilterNow(*st);
                return 0;
            }
            break;
        case WM_NOTIFY: return onNotify(*st, reinterpret_cast<NMHDR*>(l));
        case WM_APP_TOGGLE: {
            HTREEITEM item = reinterpret_cast<HTREEITEM>(l);
            size_t idx = 0;
            if (nodeOf(*st, item, idx)) TreeView_Expand(st->tree, item, TVE_TOGGLE);  // item may be gone after a rebuild
            return 0;
        }
        case library::WM_LIBRARY_CHANGED: {
            st->scanning = w != 0;
            st->scanned = int(l);
            // Show new songs once the scan is done (rebuilding collapses the tree, so not after every
            // batch), or right away while the tree is still empty.
            const bool changed = st->lib->ok() && st->lib->db().songCount() != st->builtCount;
            if (changed && (!st->scanning || st->nodes.empty())) rebuild(*st);
            else updateStatus(*st);
            return 0;
        }
        case WM_DRAWITEM: {
            auto* di = reinterpret_cast<DRAWITEMSTRUCT*>(l);
            if (di->CtlID != kIdClear && di->CtlID != kIdMenu) break;
            const bool pressed = (di->itemState & ODS_SELECTED) != 0;
            HBRUSH bg = CreateSolidBrush(pressed ? mix(st->colors.background, st->colors.text, 25) : st->colors.background);
            FillRect(di->hDC, &di->rcItem, bg);
            DeleteObject(bg);
            SetBkMode(di->hDC, TRANSPARENT);
            SetTextColor(di->hDC, st->colors.text);
            HGDIOBJ old = SelectObject(di->hDC, st->symbolFont);
            RECT rc = di->rcItem;
            DrawTextW(di->hDC, di->CtlID == kIdClear ? L"✕" : L"⚙", -1, &rc,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(di->hDC, old);
            return TRUE;
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC: {
            HDC dc = reinterpret_cast<HDC>(w);
            SetTextColor(dc, st->colors.text);
            SetBkColor(dc, st->colors.background);
            return reinterpret_cast<LRESULT>(st->bgBrush);
        }
        case WM_ERASEBKGND: {
            RECT rc;
            GetClientRect(h, &rc);
            FillRect(reinterpret_cast<HDC>(w), &rc, st->bgBrush);
            return 1;
        }
        case WM_DPICHANGED: {
            st->dpi = HIWORD(w);
            const RECT* r = reinterpret_cast<const RECT*>(l);
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            applyFonts(*st);
            layout(*st);
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            KillTimer(h, kSearchTimer);
            st->lib->setNotifyWindow(nullptr);
            if (st->font) DeleteObject(st->font);
            if (st->symbolFont) DeleteObject(st->symbolFont);
            if (st->bgBrush) DeleteObject(st->bgBrush);
            if (st->blankIcons) ImageList_Destroy(st->blankIcons);  // the tree is destroyed with this window
            g_state.reset();
            return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// Where to put the window: right next to the owner, on the same monitor.
void initialPlacement(State& st, HWND owner, int& x, int& y, int& w, int& h) {
    w = scaled(st, 420);
    h = scaled(st, 640);
    RECT or_{};
    GetWindowRect(owner, &or_);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT& wa = mi.rcWork;
    h = std::min<int>(h, wa.bottom - wa.top);
    x = or_.right;
    if (x + w > wa.right) x = or_.left - w;  // no room on the right: try the left
    if (x < wa.left) x = std::max<int>(wa.left, wa.right - w);
    y = std::min<int>(or_.top, wa.bottom - h);
    if (y < wa.top) y = wa.top;
}

}  // namespace

void LibraryWindow::show(HWND owner, HINSTANCE hinst, library::Library& library, Callbacks callbacks, Colors colors) {
    if (g_state && g_state->hwnd) {
        g_state->lib = &library;
        g_state->callbacks = std::move(callbacks);
        if (IsIconic(g_state->hwnd)) ShowWindow(g_state->hwnd, SW_RESTORE);
        SetForegroundWindow(g_state->hwnd);
        SetFocus(g_state->search);
        return;
    }

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_TREEVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(hinst, MAKEINTRESOURCEW(101));  // resources/app.rc: IDI_APPICON
    wc.lpszClassName = kClassName;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;

    g_state = std::make_unique<State>();
    State& st = *g_state;
    st.lib = &library;
    st.callbacks = std::move(callbacks);
    st.colors = colors;
    st.bgBrush = CreateSolidBrush(colors.background);
    st.dpi = GetDpiForWindow(owner);
    if (!st.dpi) st.dpi = 96;

    int x, y, w, h;
    initialPlacement(st, owner, x, y, w, h);
    st.hwnd = CreateWindowExW(0, kClassName, L"Library", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, w, h, owner,
                              nullptr, hinst, nullptr);
    if (!st.hwnd) {
        g_state.reset();
        return;
    }

    st.clearBtn = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 10, 10, st.hwnd,
                                  reinterpret_cast<HMENU>(INT_PTR(kIdClear)), hinst, nullptr);
    st.menuBtn = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 10, 10, st.hwnd,
                                 reinterpret_cast<HMENU>(INT_PTR(kIdMenu)), hinst, nullptr);
    st.search = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, 0, 0, 10,
                                10, st.hwnd, reinterpret_cast<HMENU>(INT_PTR(kIdSearch)), hinst, nullptr);
    st.tree = CreateWindowExW(0, WC_TREEVIEWW, L"",
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | TVS_SHOWSELALWAYS | TVS_FULLROWSELECT |
                                  TVS_NOHSCROLL,
                              0, 0, 10, 10, st.hwnd, reinterpret_cast<HMENU>(INT_PTR(kIdTree)), hinst, nullptr);
    st.status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, 0, 0, 10, 10,
                                st.hwnd, reinterpret_cast<HMENU>(INT_PTR(kIdStatus)), hinst, nullptr);

    SetWindowTheme(st.tree, L"Explorer", nullptr);
    TreeView_SetBkColor(st.tree, colors.background);
    TreeView_SetTextColor(st.tree, colors.text);
    TreeView_SetExtendedStyle(st.tree, TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
    SendMessageW(st.search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Enter search terms here"));
    SetWindowSubclass(st.search, SearchSubclass, 1, 0);
    applyFonts(st);
    layout(st);

    library.setNotifyWindow(st.hwnd);
    st.scanning = library.scanning();
    st.scanned = library.scannedFiles();
    rebuild(st);

    ShowWindow(st.hwnd, SW_SHOW);
    SetFocus(st.search);
}

void LibraryWindow::close() {
    if (g_state && g_state->hwnd) DestroyWindow(g_state->hwnd);
}
