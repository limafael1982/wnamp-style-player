#include "ui/LibraryWindow.h"

#include <objbase.h>
#include <commctrl.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cwctype>
#include <memory>

#include "library/Utf.h"
#include "skin/SpritesLib.h"
#include "skin/SpritesPl.h"
#include "ui/FolderPicker.h"

namespace {

constexpr wchar_t kClassName[] = L"WnampLibraryWindow";

constexpr int kIdClear = 1;
constexpr int kIdSearch = 2;
constexpr int kIdMenu = 3;
constexpr int kIdTree = 4;
constexpr int kIdStatus = 5;
constexpr UINT_PTR kSearchTimer = 1;
constexpr UINT_PTR kCaretTimer = 77;  // blink of the skinned search box caret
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

    // Skinned frame (the skin has library.bmp): a borderless window whose frame is drawn from the skin.
    std::shared_ptr<Skin> skin;
    int scale = 1;           // integer skin scale (follows the main window)
    bool active = true;      // title bar drawn active/inactive
    bool closeDown = false;  // the left button went down on the close button
    HDC frameDC = nullptr;   // back buffer the frame is composed in
    HBITMAP frameBmp = nullptr;
    HGDIOBJ frameOld = nullptr;
    uint32_t* frameBits = nullptr;
    int frameW = 0, frameH = 0;
    RECT searchBox{};          // skinned: the box drawn around the search edit
    bool sbDrag = false;       // dragging the scroll handle
    int sbDragOff = 0;         // mouse y inside the handle
    std::wstring statusText;   // the status line; drawn in the bitmap font when the skin has one
    bool statusBitmap = false;
    int searchScroll = 0;         // skinned search box: pixels scrolled out to the left
    int searchAnchor = 0;         // where a mouse selection started
    bool searchCaretOn = true;    // caret blink phase
    int sbPos = -1, sbMax = -1, sbPage = -1;  // tree scroll state at the last repaint of the handle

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

// ---- skinned frame ------------------------------------------------------------------------------
namespace pl = sprites_pl;
namespace sl = sprites_lib;

const Image* frameImage(const State& st) {
    const Image* img = st.skin ? st.skin->image(L"library") : nullptr;
    return img && img->valid() ? img : nullptr;
}

// True when the window is drawn from the skin (it has a library.bmp); otherwise it is an ordinary window.
bool skinnedFrame(const State& st) { return frameImage(st) != nullptr; }

// Sheets made before the search-box buttons existed are shorter: those buttons are then drawn plainly.
const Image* buttonSheet(const State& st) {
    const Image* img = frameImage(st);
    return img && img->h >= sl::kSheetHeightWithButtons ? img : nullptr;
}

// A size in 96-dpi pixels: times the integer skin scale in a skinned window, DPI-scaled otherwise.
int ui(const State& st, int v) { return skinnedFrame(st) ? v * st.scale : scaled(st, v); }

struct FrameRects {
    RECT inner;   // where the controls go, between the frame pieces
    RECT close;   // close button hit area
    RECT status;  // the black status display in the bottom bar
    RECT scroll;  // the strip of the right border that holds the scroll bar
    int trackTop, trackBottom;  // vertical range the scroll handle moves in
};

// Device-pixel rectangles for a client area of cw x ch. Frame sizes are in skin pixels, times the scale.
FrameRects frameRects(const State& st, int cw, int ch) {
    const int S = st.scale;
    const int barTop = ch - pl::kBottomH * S;
    FrameRects f;
    f.inner = RECT{pl::kLeftW * S, pl::kTopH * S, cw - pl::kRightW * S, barTop};
    f.close = RECT{cw - pl::kCloseFromRight * S, pl::kCloseY * S,
                   cw - (pl::kCloseFromRight - pl::kCloseSize) * S, (pl::kCloseY + pl::kCloseSize) * S};
    f.status = RECT{pl::kLeftW * S, barTop + 8 * S, cw - 24 * S, barTop + 25 * S};
    f.scroll = RECT{cw - pl::kRightW * S, pl::kTopH * S, cw, barTop};
    f.trackTop = (pl::kTopH + 2) * S;
    f.trackBottom = barTop - 2 * S;
    return f;
}

struct Thumb {
    RECT r;
    bool scrollable;
    int range;   // number of distinct scroll positions
    int travel;  // pixels the handle can move
};

// Where the scroll handle is, from the tree's own (hidden) vertical scroll bar.
Thumb thumbRect(const State& st, int cw, int ch) {
    const FrameRects f = frameRects(st, cw, ch);
    const int S = st.scale, th = sl::kScrollThumb.h * S;
    SCROLLINFO si{sizeof(si), SIF_ALL};
    GetScrollInfo(st.tree, SB_VERT, &si);
    Thumb t{};
    t.range = int(si.nMax) - int(si.nPage) + 1;
    t.scrollable = si.nPage > 0 && t.range > 1;
    t.travel = std::max(0, (f.trackBottom - f.trackTop) - th);
    int top = f.trackTop;
    if (t.scrollable) {
        const int pos = std::min(std::max(int(si.nPos), 0), t.range - 1);
        top += int(int64_t(pos) * t.travel / (t.range - 1));
    }
    const int x = cw - sl::kScrollFromRight * S;
    t.r = RECT{x, top, x + sl::kScrollThumb.w * S, top + th};
    return t;
}

// Follows the tree's scrolling: repaints the handle when the tree's scroll state changed.
void syncScrollbar(State& st) {
    SCROLLINFO si{sizeof(si), SIF_ALL};
    GetScrollInfo(st.tree, SB_VERT, &si);
    if (int(si.nPos) == st.sbPos && int(si.nMax) == st.sbMax && int(si.nPage) == st.sbPage) return;
    st.sbPos = int(si.nPos);
    st.sbMax = int(si.nMax);
    st.sbPage = int(si.nPage);
    RECT rc;
    GetClientRect(st.hwnd, &rc);
    const FrameRects f = frameRects(st, rc.right, rc.bottom);
    InvalidateRect(st.hwnd, &f.scroll, FALSE);
}

uint32_t opaque(COLORREF c) {
    return 0xFF000000u | (uint32_t(GetRValue(c)) << 16) | (uint32_t(GetGValue(c)) << 8) | uint32_t(GetBValue(c));
}

COLORREF blend(COLORREF a, COLORREF b, int percentB) {
    auto ch = [&](int x, int y) { return BYTE((x * (100 - percentB) + y * percentB) / 100); };
    return RGB(ch(GetRValue(a), GetRValue(b)), ch(GetGValue(a), GetGValue(b)), ch(GetBValue(a), GetBValue(b)));
}

void releaseFrameSurface(State& st) {
    if (st.frameOld) { SelectObject(st.frameDC, st.frameOld); st.frameOld = nullptr; }
    if (st.frameBmp) { DeleteObject(st.frameBmp); st.frameBmp = nullptr; }
    if (st.frameDC) { DeleteDC(st.frameDC); st.frameDC = nullptr; }
    st.frameBits = nullptr;
    st.frameW = st.frameH = 0;
}

bool ensureFrameSurface(State& st, HDC ref, int w, int h) {
    if (st.frameBits && st.frameW == w && st.frameH == h) return true;
    releaseFrameSurface(st);
    st.frameDC = CreateCompatibleDC(ref);
    if (!st.frameDC) return false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    st.frameBmp = CreateDIBSection(st.frameDC, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!st.frameBmp || !bits) {
        releaseFrameSurface(st);
        return false;
    }
    st.frameOld = SelectObject(st.frameDC, st.frameBmp);
    st.frameBits = static_cast<uint32_t*>(bits);
    st.frameW = w;
    st.frameH = h;
    return true;
}

// Copies `src` of the frame sheet to device position (dx, dy), scaled up by the integer skin scale and
// clipped to [.., clipR) x [.., clipB).
void blitSprite(State& st, const Image& img, const Rect& src, int dx, int dy, int clipR = INT_MAX,
                int clipB = INT_MAX) {
    const int S = st.scale;
    const int x0 = std::max(dx, 0), x1 = std::min({dx + src.w * S, clipR, st.frameW});
    const int y0 = std::max(dy, 0), y1 = std::min({dy + src.h * S, clipB, st.frameH});
    for (int y = y0; y < y1; ++y) {
        const int sy = src.y + (y - dy) / S;
        if (sy < 0 || sy >= img.h) continue;
        uint32_t* row = st.frameBits + size_t(y) * size_t(st.frameW);
        const uint32_t* srow = img.px.data() + size_t(sy) * size_t(img.w);
        for (int x = x0; x < x1; ++x) {
            const int sx = src.x + (x - dx) / S;
            if (sx < 0 || sx >= img.w) continue;
            row[x] = srow[sx] | 0xFF000000u;
        }
    }
}

// Repeats `tile` horizontally over device range [x0, x1), clipping the last one.
void tileH(State& st, const Image& img, const Rect& tile, int x0, int x1, int y) {
    for (int x = x0; x < x1; x += tile.w * st.scale) blitSprite(st, img, tile, x, y, x1);
}

void fillBits(State& st, const RECT& r, uint32_t px) {
    for (int y = std::max<int>(r.top, 0); y < std::min<int>(r.bottom, st.frameH); ++y) {
        uint32_t* row = st.frameBits + size_t(y) * size_t(st.frameW);
        for (int x = std::max<int>(r.left, 0); x < std::min<int>(r.right, st.frameW); ++x) row[x] = px;
    }
}

// Draws one sprite of the sheet straight onto a DC (used by the owner-drawn buttons).
void drawSprite(HDC dc, const Image& img, const Rect& r, int dx, int dy, int S) {
    const int w = r.w * S, h = r.h * S;
    HDC mem = CreateCompatibleDC(dc);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp && bits) {
        auto* out = static_cast<uint32_t*>(bits);
        for (int y = 0; y < h; ++y) {
            const int sy = r.y + y / S;
            if (sy < 0 || sy >= img.h) continue;
            for (int x = 0; x < w; ++x) {
                const int sx = r.x + x / S;
                if (sx >= 0 && sx < img.w) out[size_t(y) * size_t(w) + size_t(x)] = img.px[size_t(sy) * size_t(img.w) + size_t(sx)] | 0xFF000000u;
            }
        }
        HGDIOBJ old = SelectObject(mem, bmp);
        BitBlt(dc, dx, dy, w, h, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
    }
    if (bmp) DeleteObject(bmp);
    DeleteDC(mem);
}

// ---- bitmap font (libfont.bmp / libfont.txt in the skin) ----------------------------------------
// A skinned window draws its text with the skin's own bitmap font: capitals only, so lower case is folded to
// upper case. A text with a character the font has no glyph for is drawn with the system font instead.

const BitmapFont* textFont(const State& st) {
    if (!skinnedFrame(st)) return nullptr;
    const BitmapFont* f = st.skin->libraryFont();
    return f && f->valid() ? f : nullptr;
}

// Upper case, with typographic punctuation folded to what the font has.
std::wstring foldForFont(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) {
        switch (c) {
            case 0x2018: case 0x2019: c = L'\''; break;
            case 0x201C: case 0x201D: c = L'"'; break;
            case 0x2013: case 0x2014: c = L'-'; break;
            case 0x00A0: c = L' '; break;
            default: break;
        }
    }
    if (!out.empty()) CharUpperBuffW(out.data(), static_cast<DWORD>(out.size()));
    return out;
}

bool canRender(const BitmapFont& f, const std::wstring& folded) {
    for (wchar_t c : folded)
        if (c != L' ' && !f.cells.count(c)) return false;
    return true;
}

int textAdvance(const BitmapFont& f, size_t chars, int S) {
    return chars ? int(chars) * (f.cellW + f.spacing) * S - f.spacing * S : 0;
}

struct TextBitmap {
    int w = 0, h = 0;
    std::vector<uint32_t> px;  // 0xFFRRGGBB, top-down
};

// Draws `folded` (already folded, and renderable) with the bitmap font: ink in `color` on `bg`, scaled by the
// skin scale, cut off at maxW device pixels.
TextBitmap renderText(const State& st, const BitmapFont& f, const std::wstring& folded, COLORREF color, COLORREF bg,
                      int maxW) {
    const int S = st.scale;
    TextBitmap tb;
    tb.w = std::max(0, std::min(maxW, textAdvance(f, folded.size(), S)));
    tb.h = f.cellH * S;
    if (tb.w == 0) return tb;
    tb.px.assign(size_t(tb.w) * size_t(tb.h), opaque(bg));
    const uint32_t ink = opaque(color);
    const Image& img = *f.image;
    for (size_t i = 0; i < folded.size(); ++i) {
        if (folded[i] == L' ') continue;
        const auto it = f.cells.find(folded[i]);
        if (it == f.cells.end()) continue;
        const int x0 = int(i) * (f.cellW + f.spacing) * S;
        for (int gy = 0; gy < f.cellH; ++gy) {
            const int sy = it->second.y * f.cellH + gy;
            if (sy >= img.h) break;
            for (int gx = 0; gx < f.cellW; ++gx) {
                const int sx = it->second.x * f.cellW + gx;
                if (sx >= img.w) break;
                if (((img.px[size_t(sy) * size_t(img.w) + size_t(sx)] >> 8) & 0xFF) < 128) continue;  // ink is bright
                for (int ky = 0; ky < S; ++ky)
                    for (int kx = 0; kx < S; ++kx) {
                        const int x = x0 + gx * S + kx;
                        if (x < tb.w) tb.px[size_t(gy * S + ky) * size_t(tb.w) + size_t(x)] = ink;
                    }
            }
        }
    }
    return tb;
}

// Copies rendered text into the frame back buffer.
void putPixels(State& st, const TextBitmap& tb, int dx, int dy) {
    for (int y = 0; y < tb.h; ++y) {
        const int yy = dy + y;
        if (yy < 0 || yy >= st.frameH) continue;
        for (int x = 0; x < tb.w; ++x) {
            const int xx = dx + x;
            if (xx >= 0 && xx < st.frameW) st.frameBits[size_t(yy) * size_t(st.frameW) + size_t(xx)] = tb.px[size_t(y) * size_t(tb.w) + size_t(x)];
        }
    }
}

// Copies rendered text onto a DC.
void blitPixels(HDC dc, const TextBitmap& tb, int dx, int dy) {
    if (tb.w <= 0 || tb.h <= 0) return;
    HDC mem = CreateCompatibleDC(dc);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = tb.w;
    bi.bmiHeader.biHeight = -tb.h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp && bits) {
        std::copy(tb.px.begin(), tb.px.end(), static_cast<uint32_t*>(bits));
        HGDIOBJ old = SelectObject(mem, bmp);
        BitBlt(dc, dx, dy, tb.w, tb.h, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
    }
    if (bmp) DeleteObject(bmp);
    DeleteDC(mem);
}

// Sets the status line. In a skinned window it is drawn by paintFrame in the bitmap font; the STATIC control
// (system font) is only shown when that is not possible, and in ordinary windows.
void setStatusText(State& st, const std::wstring& text) {
    st.statusText = text;
    const BitmapFont* f = textFont(st);
    st.statusBitmap = f && canRender(*f, foldForFont(text));
    SetWindowTextW(st.status, text.c_str());
    ShowWindow(st.status, st.statusBitmap ? SW_HIDE : SW_SHOW);
    if (skinnedFrame(st)) {
        RECT rc;
        GetClientRect(st.hwnd, &rc);
        const FrameRects fr = frameRects(st, rc.right, rc.bottom);
        InvalidateRect(st.hwnd, &fr.status, FALSE);
    }
}

// Draws the whole frame (title bar, side borders, bottom bar, status display, search box, scroll handle) into
// the back buffer and copies it to `dc`. The controls cover the middle; WS_CLIPCHILDREN keeps the copy away
// from them.
void paintFrame(State& st, HDC dc) {
    const Image* img = frameImage(st);
    RECT rc;
    GetClientRect(st.hwnd, &rc);
    const int cw = rc.right, ch = rc.bottom, S = st.scale;
    if (!img || cw <= 0 || ch <= 0 || !ensureFrameSurface(st, dc, cw, ch)) return;
    std::fill(st.frameBits, st.frameBits + size_t(cw) * size_t(ch), 0xFF000000u);

    const bool a = st.active;
    const Rect tl = a ? pl::kTopLeftActive : pl::kTopLeftInactive;
    const Rect ti = a ? pl::kTitleActive : pl::kTitleInactive;
    const Rect tt = a ? pl::kTopTileActive : pl::kTopTileInactive;
    const Rect tr = a ? pl::kTopRightActive : pl::kTopRightInactive;
    const int titleX = (cw - ti.w * S) / 2;
    blitSprite(st, *img, tl, 0, 0);
    blitSprite(st, *img, tr, cw - tr.w * S, 0);
    blitSprite(st, *img, ti, titleX, 0);
    tileH(st, *img, tt, tl.w * S, titleX, 0);
    tileH(st, *img, tt, titleX + ti.w * S, cw - tr.w * S, 0);

    const int barTop = ch - pl::kBottomH * S;
    for (int y = pl::kTopH * S; y < barTop; y += pl::kLeftTile.h * S) {
        blitSprite(st, *img, pl::kLeftTile, 0, y, cw, barTop);
        blitSprite(st, *img, pl::kRightTile, cw - pl::kRightW * S, y, cw, barTop);
    }

    blitSprite(st, *img, pl::kBottomLeft, 0, barTop);
    blitSprite(st, *img, pl::kBottomRight, cw - pl::kBottomRight.w * S, barTop);
    tileH(st, *img, pl::kBottomTile, pl::kBottomLeft.w * S, cw - pl::kBottomRight.w * S, barTop);

    // Black display for the status line (the STATIC control sits on top of it).
    const FrameRects f = frameRects(st, cw, ch);
    fillBits(st, f.status, opaque(st.colors.background));
    if (st.statusBitmap) {
        if (const BitmapFont* bf = textFont(st)) {
            const int pad = 3 * S, avail = int(f.status.right - f.status.left) - 2 * pad;
            const TextBitmap tb = renderText(st, *bf, foldForFont(st.statusText), st.colors.text,
                                             st.colors.background, avail);
            putPixels(st, tb, f.status.left + pad, f.status.top + (int(f.status.bottom - f.status.top) - tb.h) / 2);
        }
    }

    // Box around the search edit: a thin outline in the skin's text colour, dimmed.
    if (st.searchBox.right > st.searchBox.left) {
        fillBits(st, st.searchBox, opaque(blend(st.colors.background, st.colors.text, 40)));
        RECT inner = st.searchBox;
        InflateRect(&inner, -S, -S);
        fillBits(st, inner, opaque(st.colors.background));
    }

    // Scroll handle in the right border.
    const Thumb t = thumbRect(st, cw, ch);
    blitSprite(st, *img, st.sbDrag ? sl::kScrollThumbDown : sl::kScrollThumb, t.r.left, t.r.top);

    BitBlt(dc, 0, 0, cw, ch, st.frameDC, 0, 0, SRCCOPY);
}

void layoutSkinned(State& st, int w, int h) {
    const FrameRects f = frameRects(st, w, h);
    const int S = st.scale;
    const int ix = f.inner.left, iy = f.inner.top, iw = f.inner.right - f.inner.left;
    const int m = 3 * S, rowH = 20 * S, btn = sl::kButtonSize * S;
    const int btnY = iy + m + (rowH - btn) / 2;
    MoveWindow(st.clearBtn, ix + m, btnY, btn, btn, TRUE);
    MoveWindow(st.menuBtn, ix + iw - m - btn, btnY, btn, btn, TRUE);

    st.searchBox = RECT{ix + 2 * m + btn, iy + m, ix + iw - 2 * m - btn, iy + m + rowH};
    const int eh = 14 * S;
    MoveWindow(st.search, st.searchBox.left + 2 * S, st.searchBox.top + (rowH - eh) / 2,
               std::max(10, int(st.searchBox.right - st.searchBox.left) - 4 * S), eh, TRUE);

    // The tree is made wider than its visible part and clipped with a window region, which hides its native
    // vertical scroll bar: the skin's own scroll bar in the right border replaces it.
    const int treeY = iy + 2 * m + rowH;
    const int th = std::max(ui(st, 40), int(f.inner.bottom) - treeY);
    MoveWindow(st.tree, ix, treeY, iw + GetSystemMetrics(SM_CXVSCROLL), th, TRUE);
    SetWindowRgn(st.tree, CreateRectRgn(0, 0, iw, th), TRUE);  // the window owns the region now

    const int pad = 2 * S;
    MoveWindow(st.status, f.status.left + pad, f.status.top, std::max(0, int(f.status.right - f.status.left) - 2 * pad),
               f.status.bottom - f.status.top, TRUE);
}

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
    const int bs = ui(st, 9) | 1;                             // odd size: the +/- lines sit in the middle
    const int left = tr.left - st.iconW / 2 - bs / 2 - ui(st, 2);
    const int top = (tr.top + tr.bottom - bs) / 2;
    HDC dc = cd->nmcd.hdc;
    HPEN pen = CreatePen(PS_SOLID, 1, st.colors.text);
    HBRUSH fill = CreateSolidBrush(st.colors.background);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HGDIOBJ oldBrush = SelectObject(dc, fill);
    Rectangle(dc, left, top, left + bs, top + bs);
    const int mid = bs / 2, inset = ui(st, 2);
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
    setStatusText(st, text);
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
    if (skinnedFrame(st)) {
        layoutSkinned(st, w, h);
        return;
    }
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
    const bool skinned = skinnedFrame(st);
    if (skinned) {
        // The skin's playlist font (pledit.txt), at the playlist's size, scaled with the skin.
        const std::wstring face = st.colors.font.empty() ? std::wstring(L"Arial") : st.colors.font;
        st.font = CreateFontW(-11 * st.scale, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                              face.c_str());
    } else {
        st.font = CreateFontW(-MulDiv(9, int(st.dpi), 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                              L"Segoe UI");
    }
    st.symbolFont = CreateFontW(-MulDiv(11, int(st.dpi), 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI Symbol");
    for (HWND h : {st.search, st.tree, st.status}) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(st.font), TRUE);
    // Skinned rows are as tall as the playlist's (13 skin pixels).
    TreeView_SetItemHeight(st.tree, skinned ? pl::kRowH * st.scale : scaled(st, 20));

    // Blank (fully transparent) icon that reserves the room for the +/- box.
    st.iconW = skinned ? 13 * st.scale : scaled(st, 14);
    const int iconH = skinned ? 13 * st.scale : scaled(st, 16);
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

// Keeps the skin's scroll handle in step with the tree (scrolling by wheel, keys, expanding, ...).
LRESULT CALLBACK TreeSubclass(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    const LRESULT r = DefSubclassProc(h, m, w, l);
    if (g_state && g_state->tree == h && m != WM_NCDESTROY && skinnedFrame(*g_state)) syncScrollbar(*g_state);
    return r;
}

// ---- skinned search box ----------------------------------------------------------------------------
// The EDIT keeps doing the editing (keys, clipboard, undo, selection); in a skinned window its look is drawn
// here: with the bitmap font (fixed advance, so positions are simple) or, for text the font cannot show, with
// the skin's system font.

struct SearchMetrics {
    const BitmapFont* font = nullptr;  // null: system font
    std::wstring text;                 // what is drawn (folded to capitals for the bitmap font)
    HDC dc = nullptr;                  // selected with the system font
    int S = 1;
    int x(int i) const {
        if (i <= 0) return 0;
        if (font) return i * (font->cellW + font->spacing) * S;
        SIZE sz{};
        GetTextExtentPoint32W(dc, text.c_str(), i, &sz);
        return sz.cx;
    }
    int height() const {
        if (font) return font->cellH * S;
        SIZE sz{};
        GetTextExtentPoint32W(dc, L"Ag", 2, &sz);
        return sz.cy;
    }
};

std::wstring rawEditText(HWND h) {
    const int n = GetWindowTextLengthW(h);
    std::wstring t(size_t(n) + 1, L'\0');
    t.resize(size_t(GetWindowTextW(h, t.data(), n + 1)));
    return t;
}

void prepSearch(State& st, HWND h, HDC dc, std::wstring& raw, SearchMetrics& mt) {
    raw = rawEditText(h);
    mt.S = st.scale;
    mt.dc = dc;
    const std::wstring folded = foldForFont(raw);
    const BitmapFont* f = textFont(st);
    if (f && canRender(*f, folded)) {
        mt.font = f;
        mt.text = folded;
    } else {
        mt.font = nullptr;
        mt.text = raw;
    }
}

int searchHit(State& st, HWND h, int px) {
    HDC dc = GetDC(h);
    HGDIOBJ old = SelectObject(dc, st.font);
    std::wstring raw;
    SearchMetrics mt;
    prepSearch(st, h, dc, raw, mt);
    const int target = px + st.searchScroll - st.scale;
    int best = 0, bestD = 1 << 30;
    for (int i = 0; i <= int(raw.size()); ++i) {
        int d = mt.x(i) - target;
        if (d < 0) d = -d;
        if (d < bestD) { bestD = d; best = i; }
    }
    SelectObject(dc, old);
    ReleaseDC(h, dc);
    return best;
}

void paintSearch(State& st, HWND h) {
    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    const int cw = rc.right, ch = rc.bottom, S = st.scale, ox = S;
    HDC dc = CreateCompatibleDC(wdc);
    HBITMAP bmp = CreateCompatibleBitmap(wdc, cw, ch);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    HGDIOBJ oldFont = SelectObject(dc, st.font);
    HBRUSH bgb = CreateSolidBrush(st.colors.background);
    FillRect(dc, &rc, bgb);
    DeleteObject(bgb);
    SetBkMode(dc, OPAQUE);

    std::wstring raw;
    SearchMetrics mt;
    prepSearch(st, h, dc, raw, mt);
    const int len = int(raw.size());
    DWORD a = 0, b = 0;
    SendMessageW(h, EM_GETSEL, reinterpret_cast<WPARAM>(&a), reinterpret_cast<LPARAM>(&b));
    a = std::min<DWORD>(a, DWORD(len));
    b = std::min<DWORD>(b, DWORD(len));
    const bool focused = GetFocus() == h;
    const int th = mt.height(), ty = (ch - th) / 2;

    // Keep the caret in view.
    const int cx = mt.x(int(b));
    if (mt.x(len) + ox + S <= cw) st.searchScroll = 0;
    else {
        if (cx - st.searchScroll > cw - ox - 2 * S) st.searchScroll = cx - (cw - ox - 2 * S);
        if (cx < st.searchScroll) st.searchScroll = cx;
        if (st.searchScroll < 0) st.searchScroll = 0;
    }

    auto segment = [&](int from, int to, COLORREF fg, COLORREF bg) {
        if (to <= from) return;
        const int x0 = ox + mt.x(from) - st.searchScroll, w = mt.x(to) - mt.x(from);
        RECT r{x0, ty, x0 + w, ty + th};
        HBRUSH br = CreateSolidBrush(bg);
        FillRect(dc, &r, br);
        DeleteObject(br);
        const std::wstring part = mt.text.substr(size_t(from), size_t(to - from));
        if (mt.font) {
            blitPixels(dc, renderText(st, *mt.font, part, fg, bg, w), x0, ty);
        } else {
            SetTextColor(dc, fg);
            SetBkColor(dc, bg);
            TextOutW(dc, x0, ty, part.c_str(), int(part.size()));
        }
    };

    if (len == 0) {
        const std::wstring hint = L"ENTER SEARCH TERMS HERE";
        const COLORREF dim = blend(st.colors.background, st.colors.text, 50);
        const BitmapFont* f = textFont(st);
        if (f) blitPixels(dc, renderText(st, *f, hint, dim, st.colors.background, cw - ox), ox, (ch - f->cellH * S) / 2);
    } else if (focused && a != b) {
        segment(0, int(a), st.colors.text, st.colors.background);
        segment(int(a), int(b), st.colors.current, st.colors.selectedBg);
        segment(int(b), len, st.colors.text, st.colors.background);
    } else {
        segment(0, len, st.colors.text, st.colors.background);
    }
    if (focused && a == b && st.searchCaretOn) {
        const int x0 = ox + cx - st.searchScroll - (cx > 0 ? S : 0);
        RECT r{x0, ty, x0 + S, ty + th};
        HBRUSH br = CreateSolidBrush(st.colors.text);
        FillRect(dc, &r, br);
        DeleteObject(br);
    }

    BitBlt(wdc, 0, 0, cw, ch, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(h, &ps);
}

bool searchHandle(State& st, HWND h, UINT m, WPARAM w, LPARAM l, LRESULT& out) {
    switch (m) {
        case WM_ERASEBKGND: out = 1; return true;
        case WM_PAINT: paintSearch(st, h); out = 0; return true;
        case WM_SETFOCUS:
            out = DefSubclassProc(h, m, w, l);
            DestroyCaret();  // the native caret would sit where the system font puts it
            st.searchCaretOn = true;
            SetTimer(h, kCaretTimer, 530, nullptr);
            InvalidateRect(h, nullptr, FALSE);
            return true;
        case WM_KILLFOCUS:
            KillTimer(h, kCaretTimer);
            out = DefSubclassProc(h, m, w, l);
            InvalidateRect(h, nullptr, FALSE);
            return true;
        case WM_TIMER:
            if (w != kCaretTimer) return false;
            st.searchCaretOn = !st.searchCaretOn;
            InvalidateRect(h, nullptr, FALSE);
            out = 0;
            return true;
        case WM_LBUTTONDOWN: {
            if (GetFocus() != h) SetFocus(h);
            const int i = searchHit(st, h, int(short(LOWORD(l))));
            st.searchAnchor = i;
            SendMessageW(h, EM_SETSEL, WPARAM(i), LPARAM(i));
            SetCapture(h);
            out = 0;
            return true;
        }
        case WM_LBUTTONDBLCLK:
            SendMessageW(h, EM_SETSEL, 0, -1);
            out = 0;
            return true;
        case WM_MOUSEMOVE:
            if (GetCapture() == h && (w & MK_LBUTTON)) {
                const int i = searchHit(st, h, int(short(LOWORD(l))));
                SendMessageW(h, EM_SETSEL, WPARAM(std::min(i, st.searchAnchor)), LPARAM(std::max(i, st.searchAnchor)));
                out = 0;
                return true;
            }
            return false;
        case WM_LBUTTONUP:
            if (GetCapture() == h) ReleaseCapture();
            out = 0;
            return true;
        case WM_CHAR: case WM_KEYDOWN: case WM_KEYUP: case WM_SETTEXT: case WM_PASTE: case WM_CUT:
        case WM_CLEAR: case WM_UNDO: case EM_SETSEL: case WM_SETFONT: case WM_SIZE:
            out = DefSubclassProc(h, m, w, l);
            st.searchCaretOn = true;
            InvalidateRect(h, nullptr, FALSE);
            return true;
        default: return false;
    }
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
        if (skinnedFrame(*g_state)) {
            LRESULT r = 0;
            if (searchHandle(*g_state, h, m, w, l, r)) return r;
        }
    }
    return DefSubclassProc(h, m, w, l);
}

// Skinned rows: the skin's playlist colours (selected row: the playlist's selection colours), the letter
// headers in the "current track" colour, and the label in the skin's bitmap font.
struct RowLook {
    COLORREF bg, text;
};

RowLook rowLook(State& st, HTREEITEM item, size_t idx) {
    const bool selected = (TreeView_GetItemState(st.tree, item, TVIS_SELECTED) & TVIS_SELECTED) != 0;
    const bool header = idx < st.nodes.size() && st.nodes[idx].type == Node::Type::Header;
    return RowLook{selected ? st.colors.selectedBg : st.colors.background,
                   (selected || header) ? st.colors.current : st.colors.text};
}

std::wstring itemLabel(State& st, HTREEITEM item) {
    wchar_t buf[512] = {};
    TVITEMW tv{};
    tv.mask = TVIF_TEXT;
    tv.hItem = item;
    tv.pszText = buf;
    tv.cchTextMax = 512;
    TreeView_GetItem(st.tree, &tv);
    return buf;
}

// True if the row's label can be drawn with the bitmap font (it has a glyph for every character).
bool bitmapLabel(State& st, HTREEITEM item, std::wstring& folded, const BitmapFont*& font) {
    font = textFont(st);
    if (!font) return false;
    folded = foldForFont(itemLabel(st, item));
    return canRender(*font, folded);
}

LRESULT prepaintItem(State& st, NMTVCUSTOMDRAW* cd) {
    if (!skinnedFrame(st)) return CDRF_NOTIFYPOSTPAINT;
    HTREEITEM item = reinterpret_cast<HTREEITEM>(cd->nmcd.dwItemSpec);
    const RowLook look = rowLook(st, item, static_cast<size_t>(cd->nmcd.lItemlParam));
    HBRUSH brush = CreateSolidBrush(look.bg);
    FillRect(cd->nmcd.hdc, &cd->nmcd.rc, brush);
    DeleteObject(brush);
    std::wstring folded;
    const BitmapFont* font = nullptr;
    const bool bitmap = bitmapLabel(st, item, folded, font);
    cd->clrText = bitmap ? look.bg : look.text;  // a bitmap label is drawn over the (hidden) system text, after it
    cd->clrTextBk = look.bg;
    cd->nmcd.uItemState &= ~static_cast<UINT>(CDIS_SELECTED | CDIS_FOCUS);  // no system highlight on top
    return CDRF_NOTIFYPOSTPAINT | CDRF_NEWFONT;
}

void drawBitmapLabel(State& st, const NMTVCUSTOMDRAW* cd) {
    if (!skinnedFrame(st)) return;
    HTREEITEM item = reinterpret_cast<HTREEITEM>(cd->nmcd.dwItemSpec);
    std::wstring folded;
    const BitmapFont* font = nullptr;
    if (!bitmapLabel(st, item, folded, font)) return;
    RECT tr;
    if (!TreeView_GetItemRect(st.tree, item, &tr, TRUE)) return;  // text part of the row
    const RowLook look = rowLook(st, item, static_cast<size_t>(cd->nmcd.lItemlParam));
    const int x = tr.left + 2 * st.scale;
    const TextBitmap tb = renderText(st, *font, folded, look.text, look.bg, int(cd->nmcd.rc.right) - x - st.scale);
    if (tb.w <= 0) return;
    const int y = cd->nmcd.rc.top + (int(cd->nmcd.rc.bottom - cd->nmcd.rc.top) - tb.h) / 2;
    blitPixels(cd->nmcd.hdc, tb, x, y);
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
                case CDDS_ITEMPREPAINT: return prepaintItem(st, cd);
                case CDDS_ITEMPOSTPAINT:
                    drawBitmapLabel(st, cd);
                    drawExpandBox(st, cd);
                    return CDRF_DODEFAULT;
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
            if (skinnedFrame(*st)) InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(l);
            if (skinnedFrame(*st)) {
                mm->ptMinTrackSize.x = pl::kMinW * st->scale;
                mm->ptMinTrackSize.y = (pl::kTopH + pl::kBottomH) * st->scale + scaled(*st, 170);
            } else {
                mm->ptMinTrackSize.x = scaled(*st, 260);
                mm->ptMinTrackSize.y = scaled(*st, 240);
            }
            return 0;
        }
        case WM_NCCALCSIZE:
            if (skinnedFrame(*st) && w) return 0;  // no non-client area: the whole window is the skin's frame
            break;
        case WM_NCHITTEST: {
            if (!skinnedFrame(*st)) break;
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            ScreenToClient(h, &p);
            RECT rc;
            GetClientRect(h, &rc);
            const int S = st->scale, cw = rc.right, ch = rc.bottom;
            const FrameRects f = frameRects(*st, cw, ch);
            if (PtInRect(&f.close, p)) return HTCLIENT;  // handled by WM_LBUTTONDOWN/UP
            const int edge = 3 * S, grip = pl::kGripSize * S;
            const bool left = p.x < edge, right = p.x >= cw - edge, bottom = p.y >= ch - edge;
            if (p.x >= cw - grip && p.y >= ch - grip) return HTBOTTOMRIGHT;  // the grip drawn in the corner
            if (bottom) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
            if (p.y >= pl::kTopH * S) return left ? HTLEFT : right ? HTRIGHT : HTCLIENT;
            return HTCAPTION;  // drag by the title bar
        }
        case WM_PAINT: {
            if (!skinnedFrame(*st)) break;
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            paintFrame(*st, dc);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_ACTIVATE:
            st->active = LOWORD(w) != WA_INACTIVE;
            if (skinnedFrame(*st)) InvalidateRect(h, nullptr, FALSE);
            break;
        case WM_LBUTTONDOWN: {
            if (!skinnedFrame(*st)) break;
            RECT rc;
            GetClientRect(h, &rc);
            const FrameRects f = frameRects(*st, rc.right, rc.bottom);
            const POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            if (PtInRect(&f.close, p)) {
                st->closeDown = true;
                SetCapture(h);
            } else if (PtInRect(&f.scroll, p)) {
                const Thumb t = thumbRect(*st, rc.right, rc.bottom);
                if (t.scrollable) {
                    if (PtInRect(&t.r, p)) {  // grab the handle
                        st->sbDrag = true;
                        st->sbDragOff = p.y - t.r.top;
                        SetCapture(h);
                    } else {  // click in the track: one page up or down
                        SendMessageW(st->tree, WM_VSCROLL, p.y < t.r.top ? SB_PAGEUP : SB_PAGEDOWN, 0);
                    }
                    InvalidateRect(h, &f.scroll, FALSE);
                }
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!st->sbDrag) break;
            RECT rc;
            GetClientRect(h, &rc);
            const FrameRects f = frameRects(*st, rc.right, rc.bottom);
            const Thumb t = thumbRect(*st, rc.right, rc.bottom);
            if (t.scrollable && t.travel > 0) {
                const int y = std::min(std::max(GET_Y_LPARAM(l) - st->sbDragOff - f.trackTop, 0), t.travel);
                const int want = int(int64_t(y) * (t.range - 1) / t.travel);
                SCROLLINFO si{sizeof(si), SIF_POS};
                GetScrollInfo(st->tree, SB_VERT, &si);
                // The tree scrolls one row per line message; redraw once at the end.
                SendMessageW(st->tree, WM_SETREDRAW, FALSE, 0);
                for (int d = want - int(si.nPos); d > 0; --d) SendMessageW(st->tree, WM_VSCROLL, SB_LINEDOWN, 0);
                for (int d = want - int(si.nPos); d < 0; ++d) SendMessageW(st->tree, WM_VSCROLL, SB_LINEUP, 0);
                SendMessageW(st->tree, WM_SETREDRAW, TRUE, 0);
                RedrawWindow(st->tree, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
            }
            InvalidateRect(h, &f.scroll, FALSE);
            return 0;
        }
        case WM_LBUTTONUP: {
            if (st->sbDrag) {
                st->sbDrag = false;
                ReleaseCapture();
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            if (!st->closeDown) break;
            st->closeDown = false;
            ReleaseCapture();
            RECT rc;
            GetClientRect(h, &rc);
            const FrameRects f = frameRects(*st, rc.right, rc.bottom);
            const POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            if (PtInRect(&f.close, p)) DestroyWindow(h);  // nothing touches *st after this
            return 0;
        }
        case WM_CAPTURECHANGED:
            st->closeDown = false;
            st->sbDrag = false;
            break;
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
            if (const Image* sheet = buttonSheet(*st)) {  // skinned: sprites from library.bmp
                const bool clear = di->CtlID == kIdClear;
                const Rect& spr = clear ? (pressed ? sl::kClearBtnDown : sl::kClearBtn)
                                        : (pressed ? sl::kMenuBtnDown : sl::kMenuBtn);
                drawSprite(di->hDC, *sheet, spr, di->rcItem.left, di->rcItem.top, st->scale);
                return TRUE;
            }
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
            if (skinnedFrame(*st)) return 1;  // the frame paints everything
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
            releaseFrameSurface(*st);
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

// Picks the window style for the current skin: borderless (WS_POPUP) when the frame is drawn from the skin,
// an ordinary resizable window otherwise. WM_NCCALCSIZE/WM_NCHITTEST do the rest.
void applyFrameMode(State& st) {
    const DWORD cur = static_cast<DWORD>(GetWindowLongPtrW(st.hwnd, GWL_STYLE));
    const DWORD base = skinnedFrame(st) ? (WS_POPUP | WS_THICKFRAME) : WS_OVERLAPPEDWINDOW;
    const DWORD want = base | WS_CLIPCHILDREN | (cur & (WS_VISIBLE | WS_MINIMIZE | WS_MAXIMIZE));
    if (want == cur) return;
    SetWindowLongPtrW(st.hwnd, GWL_STYLE, static_cast<LONG_PTR>(static_cast<LONG>(want)));
    SetWindowPos(st.hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

// Everything that differs between a skinned and an ordinary window besides the frame itself.
void applyLook(State& st) {
    const bool skinned = skinnedFrame(st);
    // Skinned rows are painted with the skin's colours: no visual theme (it would draw its own selection).
    if (skinned) SetWindowTheme(st.tree, L"", L"");
    else SetWindowTheme(st.tree, L"Explorer", nullptr);
    // The search box gets its outline from the frame; an ordinary one keeps the system border.
    const DWORD es = static_cast<DWORD>(GetWindowLongPtrW(st.search, GWL_STYLE));
    const DWORD wantEs = skinned ? (es & ~static_cast<DWORD>(WS_BORDER)) : (es | WS_BORDER);
    if (wantEs != es) {
        SetWindowLongPtrW(st.search, GWL_STYLE, static_cast<LONG_PTR>(static_cast<LONG>(wantEs)));
        SetWindowPos(st.search, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    const int margin = ui(st, 2);
    SendMessageW(st.search, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELONG(margin, margin));
    if (!skinned) SetWindowRgn(st.tree, nullptr, TRUE);  // layoutSkinned clips it only when skinned
    applyFonts(st);
    setStatusText(st, st.statusText);  // bitmap font or system font, depending on the skin
    InvalidateRect(st.search, nullptr, TRUE);
}

void applyColors(State& st, const LibraryWindow::Colors& colors) {
    st.colors = colors;
    if (st.bgBrush) DeleteObject(st.bgBrush);
    st.bgBrush = CreateSolidBrush(colors.background);
    TreeView_SetBkColor(st.tree, colors.background);
    TreeView_SetTextColor(st.tree, colors.text);
}

}  // namespace

void LibraryWindow::setSkin(std::shared_ptr<Skin> skin, int scale, const Colors& colors) {
    if (!g_state || !g_state->hwnd) return;
    State& st = *g_state;
    st.skin = std::move(skin);
    st.scale = std::max(1, scale);
    applyColors(st, colors);
    applyFrameMode(st);
    applyLook(st);
    layout(st);
    RedrawWindow(st.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}

void LibraryWindow::show(HWND owner, HINSTANCE hinst, library::Library& library, Callbacks callbacks, Colors colors,
                         std::shared_ptr<Skin> skin, int scale) {
    if (g_state && g_state->hwnd) {
        g_state->lib = &library;
        g_state->callbacks = std::move(callbacks);
        setSkin(std::move(skin), scale, colors);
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
    st.skin = std::move(skin);
    st.scale = std::max(1, scale);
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
    st.status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS | SS_CENTERIMAGE, 0, 0, 10, 10,
                                st.hwnd, reinterpret_cast<HMENU>(INT_PTR(kIdStatus)), hinst, nullptr);

    TreeView_SetBkColor(st.tree, colors.background);
    TreeView_SetTextColor(st.tree, colors.text);
    TreeView_SetExtendedStyle(st.tree, TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
    SendMessageW(st.search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Enter search terms here"));
    SendMessageW(st.search, EM_LIMITTEXT, 200, 0);
    SetWindowSubclass(st.search, SearchSubclass, 1, 0);
    SetWindowSubclass(st.tree, TreeSubclass, 2, 0);
    applyFrameMode(st);
    applyLook(st);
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
