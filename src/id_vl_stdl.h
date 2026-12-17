/*
Omnispeak: A Commander Keen Reimplementation
Atari STE video backend on STDL
Copyright (C) 2026 Neil Rackett
SPDX-License-Identifier: GPL-2.0-or-later

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
*/

#ifndef ID_VL_STDL_H
#define ID_VL_STDL_H

#include <stdbool.h>
#include <stdint.h>

// The STDL backend keeps 16x16 tiles, bitmaps, masked bitmaps and sprites
// in ST interleaved planar format, converted once when the cache manager
// expands the chunk (see CAL_ExpandGrChunk). The conversions below are the
// contract between id_ca.c and id_vl_stdl.c:
//
//  - Unmasked: rows of ((bw + 1) / 2) groups, each group four plane words
//    [p0 p1 p2 p3]; the low byte of a padding group (odd bw) is zero.
//  - Masked: rows of ((bw + 1) / 2) groups of five words [mask p0 p1 p2 p3],
//    mask bit set = destination preserved; padding is masked off (0xFF).
//
// 8x8 tiles, fonts and the intro's 1bpp pictures stay in EGA format.
// bw is the width in EGA bytes (8 pixels per byte), as in the headers.

void VL_STDL_ConvertUnmasked(const uint8_t *src, uint8_t *dst, int bw, int h);
void VL_STDL_ConvertMasked(const uint8_t *src, uint8_t *dst, int bw, int h);

// Bytes needed by the converted forms.
#define VL_STDL_UNMASKED_SIZE(bw, h) ((((bw) + 1) >> 1) * 8 * (h))
#define VL_STDL_MASKED_SIZE(bw, h) ((((bw) + 1) >> 1) * 10 * (h))

// Shift a converted masked sprite of bw bytes right by px (2, 4 or 6)
// pixels into a converted masked sprite of bw + 1 bytes: the ST twin of
// CAL_ShiftSprite.
void VL_STDL_ShiftSprite(const uint8_t *src, uint8_t *dst, int bw, int h, int px);
// The same for some of the sprite's rows, where only those changed.
void VL_STDL_ShiftSpriteRows(const uint8_t *src, uint8_t *dst, int bw, int px, int row0, int rows);

// Unpack one plane of a converted unmasked bitmap into 1bpp rows of bw
// bytes, for code which reads EGA planes as monochrome pictures.
void VL_STDL_ExtractPlane(const uint8_t *src, uint8_t *dst, int bw, int h, int plane);

// Write one EGA-format 8x8 tile (32 bytes, plane-major) into a converted
// masked sprite at byte column col, row row, as opaque pixels.
void VL_STDL_PokeTile8(uint8_t *sprite, int bw, int col, int row, const uint8_t *tile);

// The Terminator intro (ck_inter.c), drawn straight into the screen's
// planes: the generic one-row-at-a-time 1bpp paths left it at about 5
// frames a second on an 8MHz machine.
//
// COMMANDER: 200 rows into bit plane 1 at byte column xb, each row lb
// zero bytes, nb bytes of src, rb zero bytes; each source row (srcStride
// bytes apart) is shown twice, as the intro's half-height bitmap is.
void VL_STDL_TermCommander(int xb, int lb, const uint8_t *src, int nb, int rb, int srcStride);
// A credit picture: two 1bpp planes (a to screen plane 2, b to plane 3)
// bw bytes wide and h rows, drawn at pixel (x, y) and clipped to the
// screen's 200 rows. What this page showed of the previous credit and
// the new one does not cover is cleared.
void VL_STDL_TermCredit(const uint8_t *a, const uint8_t *b, int bw, int h, int x, int y);
// One step of the fizzle fade: copies two pixels of each of rows y0 to
// y1 of a surface, at the x positions xs gives in turn (two a row), into
// both screen pages, so neither page needs refreshing from the other.
void VL_STDL_FizzleStep(void *src_surface, int y0, int y1, const uint16_t *xs);
// The fizzle's present for a step: always where asked (its first step,
// which moves the screen to the title, and after its last), otherwise
// only where the screen is a copy, and then once a VBL.
void VL_STDL_FizzleShow(bool always);
// Returns once at least n VBLs have passed since it last returned, so
// a loop calling it once a frame presents every nth VBL. Pacing on the
// game's 70Hz clock instead beats against the 50Hz display: the clock
// only moves at each VBL, by 1 or 2 tics, so "2 tics" is sometimes one
// VBL and sometimes three.
void VL_STDL_PaceVBLs(int n);
// The game's frame pacing, called by the refresh manager just before it
// presents a frame: holds the frame back until it has been the set
// number of VBLs since the last. A frame shown for two VBLs, then one,
// then three moves the scroll and sprites by uneven steps for even
// time, which is the jerkiness, and a 68000 at 8MHz takes from one to
// three VBLs a frame. OMNISPK.CFG's vl_frameVBLs sets the number: 1
// paces nothing, 2 to 6 hold every frame to that many (unset, 3 on an
// ST, an STE or a Mega STE and 2 on a TT or a Falcon), and 0 is
// automatic, the fewest (up to 4) that the last couple of seconds'
// frames fitted in: slower once several of them were late, faster once
// all would have fitted, and warier of that each time it did not last.
// minTics is the tics the game waits for before every frame whatever the
// pace (two in play, a demo's three): automatic pacing goes no faster
// than those take, less 8%. A demo's frames all move the game by those
// tics, so there a slower pace is a slower game, and it takes far more
// late frames to slow one past 3 VBLs.
void VL_STDL_PaceFrame(int minTics, bool demo);
// Whether the last frame was held for at least its demo's tics, less
// 8%: the demo then need not wait for them itself, which at 50Hz would
// take a frame that fits two VBLs (40ms) into a third (three tics are
// 42.9ms).
bool VL_STDL_PaceCoversDemo(void);
// The game tics a frame at the present pace moves by, or 0 where the
// game should count them from its clock: the frame after a stall,
// vl_evenTics = 0, or a pace whose time is not within 8% of a whole
// number of tics (one VBL at 50Hz, up to three at 60Hz).
int VL_STDL_PaceTics(void);
// Scrolling moves a screen page's (and the tile buffer's) origin through
// spare memory either side of it, and copies the page back when that
// runs out. PlaceForScroll, called when the refresh manager is about to
// redraw a surface whole, puts its origin where the scrolling still to
// come fits best: the view can go this many tiles each way.
void VL_STDL_PlaceForScroll(void *surface, int tilesAbove, int tilesBelow, int tilesLeft, int tilesRight);
// Called before a frame's drawing: copies back the screen page about to
// be drawn on if it has run out, now that it is off the screen (the page
// on show is never moved: the Shifter would fetch it half copied).
void VL_STDL_BeginDraw(void);
// False where presenting cannot scroll by single pixels (a plain ST:
// no scroll registers and no BLiTTER), so a scroller would jump.
bool VL_STDL_SmoothScroll(void);
// The refresh manager's 16x16 tiles (id_rf.c). A scroll brings a row or
// column of up to 21 into the tile buffer, a background tile and maybe a
// foreground one for each, and the dirty-tile refresh copies each to
// both pages. Through the generic blits, one call a tile, a tile spent
// as long on calls, checks and clipping as on its copying. A tile off
// the surface's groups goes the generic way.
//
// TileRun: n tiles into a surface, the ith at pixel (x + i * dx,
// y + i * dy): the converted unmasked tile bg[i], then the converted
// masked tile fg[i] over it, each skipped where NULL.
void VL_STDL_TileRun(void *dst_surface, int x, int y, int dx, int dy,
	const void *const *bg, const void *const *fg, int n);
// ComposeTile: what drawing the converted unmasked tile bg and then the
// converted masked tile fg leaves in a tile's place, as 16 rows of 8
// bytes at dst, for TileRun to draw as an unmasked tile.
void VL_STDL_ComposeTile(uint8_t *dst, const void *bg, const void *fg);
// Tile16m: a converted masked tile at pixel (x, y), over what is there.
void VL_STDL_Tile16m(void *dst_surface, int x, int y, const void *src);
// CopyTiles: n tiles, the ith at tile column tx[i], row ty[i], from one
// surface to the same place on another.
void VL_STDL_CopyTiles(void *src_surface, void *dst_surface, const uint8_t *tx, const uint8_t *ty, int n);

#ifdef CK_STDL_PROFILE
uint32_t VL_STDL_HashPages(void *surface);
// Per-frame records (profile log): the refresh manager notes each
// frame's tics and tiles after its present, and a demo's end dumps them.
void VL_STDL_FrameNote(int tics, int ntiles, const uint32_t *ph);
void VL_STDL_FrameDump(const char *what);
#endif
#endif
