#pragma once
// library.bmp: the frame sheet for the Library window (a .wnskn feature).
//
// It has the same layout as pledit.bmp for the frame itself (top bar, side borders, bottom bar; see
// SpritesPl.h), with a "MEDIA LIBRARY" title and a bottom bar without buttons, plus the extra sprites
// below. The scroll handle is the one already in pledit.bmp. Everything is in unscaled skin pixels.
//
// The window's text is drawn with the skin's own bitmap font, libfont.bmp + libfont.txt (see BitmapFont in
// Skin.h): white ink on black in cells of CellWidth x CellHeight; libfont.txt lists the characters of each row
// of cells. Capitals only: lower case is folded to upper case. Text with a character the font lacks is drawn
// with the system font instead.
// tools/make_library_skin.py reads this file, so the skin generator and the code cannot drift apart.
#include "skin/Sprites.h"  // Rect

namespace sprites_lib {

// Handle of the vertical scroll bar, drawn in the right border (same sprites as pledit.bmp).
inline constexpr Rect kScrollThumb{52, 53, 8, 18};
inline constexpr Rect kScrollThumbDown{61, 53, 8, 18};
inline constexpr int kScrollFromRight = 15;  // handle x = window width - 15

// Small square buttons beside the search box. New in library.bmp, below the pledit.bmp area.
inline constexpr int kButtonSize = 18;
inline constexpr Rect kClearBtn{0, 112, 18, 18};      // clears the search text
inline constexpr Rect kClearBtnDown{19, 112, 18, 18};
inline constexpr Rect kMenuBtn{38, 112, 18, 18};      // music folders / rescan menu
inline constexpr Rect kMenuBtnDown{57, 112, 18, 18};

// Sheets made before the buttons existed are shorter than this; the window then draws plain buttons.
inline constexpr int kSheetHeightWithButtons = 130;

}  // namespace sprites_lib
