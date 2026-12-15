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
// False where presenting cannot scroll by single pixels (a plain ST:
// no scroll registers and no BLiTTER), so a scroller would jump.
bool VL_STDL_SmoothScroll(void);
#ifdef CK_STDL_PROFILE
uint32_t VL_STDL_HashPages(void *surface);
#endif
#endif
