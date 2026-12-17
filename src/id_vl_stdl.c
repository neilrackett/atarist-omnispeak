/*
Omnispeak: A Commander Keen Reimplementation
Atari STE video backend on STDL
Copyright (C) 2026 Neil Rackett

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

SPDX-License-Identifier: GPL-2.0-or-later
 */

// The Atari STE video backend. It follows id_vl_dos.c: the screen is a
// 336x224 pair of pages that the game scrolls by moving their base
// pointers, and the hardware shows a 320x200 window of the active one
// through the STE's video base, LINEWIDTH and HSCROLL registers (STDL's
// hardware-scroll module). A machine without those registers (a plain
// ST, a TT, a Falcon) draws into a single page that is never shown, and
// present copies its window into STDL's own screen pages and flips, as
// the SDL backends do. Surfaces are ST interleaved planar - four
// consecutive plane words per 16 pixels - so 16x16 tiles, bitmaps and
// sprites are converted once at cache time (id_vl_stdl.h) and blitted
// with word operations; 8x8 tiles, fonts and the intro's monochrome
// pictures stay in EGA format and go through slower generic paths.

#include "id_us.h"
#include "id_vl.h"
#include "id_vl_private.h"
#include "id_vl_stdl.h"
#include "id_sd.h"
#include "id_cfg.h"
#include "id_in.h"
#include "ck_cross.h"

#include <stdlib.h>
#include <string.h>
#include <osbind.h>

#include <stdl/stdl.h>
#include "ck_build_id.h"

// mintlib: stack reserved by crt0 before the heap takes the rest of the
// TPA. The default is too small for the level loader's temporaries.
long _stksize = 64 * 1024;

// Each front-buffer page gets this much slack either side of its pixels,
// so that scrolling can move the page's base pointer instead of the
// page. When the pointer runs off one end the page is copied back to the
// other, which takes an 8MHz 68000 about 30ms a page, so there should be
// as few of those as memory allows: 16K a side is twelve tile rows of
// travel in all, 64K is 48, and Keen 4's levels are up to 100 rows tall.
// VL_STDL_PlaceForScroll puts a page where the level's travel fits best.
#define VL_STDL_SLACK_MIN 16384L
#define VL_STDL_SLACK_MAX 65536L
// Free memory, in K, at the first surface that the game needs with the
// smallest slack. It wants 2,400K at its start (CK_STDL_MIN_FREE_K), and
// has taken some 660K by the first surface; what is free beyond this is
// shared out as slack (three surfaces, two sides each), up to the most.
// A 4MB machine has 2,620K at that point and gets the most.
#define VL_STDL_SLACK_FREE_K 1800
static long vl_stdl_slack;
#define VL_STDL_SLACK vl_stdl_slack
// A screen page on show cannot be moved, so it may run this far past its
// travel until it is the page drawn on: two tiles' scroll.
#define VL_STDL_MARGIN (2 * (16 * 168 + 8))

typedef struct VL_STDL_Surface
{
	VL_SurfaceUsage use;
	int w, h;
	int groups, stride;
	// page[1] exists for the STE's front buffer only, and the blocks for
	// the front buffer and the tile buffer. A page's pixel pointer
	// drifts inside its block between lo and hi.
	// pages is 2 for the front buffer on the STE and 1 for everything
	// else, the front buffer presented by copy included.
	int pages;
	STDL_Surface *page[2];
	uint8_t *block[2];
	// Set for a block that came from GEMDOS's ST RAM (Mxalloc), not
	// malloc, so it goes back with Mfree.
	bool stRam[2];
	uint8_t *lo[2];
	// Bytes at each end of the travel that this surface does not use, so
	// that it runs out, and is copied back, on another frame than the
	// screen pages are.
	long inset;
	// A screen page is placed (VL_STDL_PlaceForScroll) when it is next
	// drawn on, not when asked: until then it may be on show, or hold
	// something drawn straight to it. placeAt is where, from lo.
	bool place[2];
	long placeAt;
	// Set for a surface big enough to be worth scrolling by moving its
	// origin rather than its contents (the tile buffer). page[0]'s
	// pixels drift inside block[0] between lo[0] and lo[0] + 2 * SLACK.
	bool canDrift;
	// (the top of a page's travel is always lo + 2 * VL_STDL_SLACK)
	int activePage;
} VL_STDL_Surface;

// STDL's own screen surface: the palette registers are programmed
// through it. On the STE nothing is drawn on it; presenting by copy
// draws each frame's window into it.
static STDL_Surface *vl_stdl_screen;

// Set at the mode set on a machine without the STE's scroll registers.
// The front buffer is then one page, never on screen, so drawing never
// waits for a flip; present copies its 320x200 window into STDL's pages
// (ST RAM, so a front buffer in TT-RAM is fine) and flips.
// vl_stdl_copyStep is the window's horizontal step: 1 where a shifted
// copy is cheap, 16 where it is not. In Hatari (SCRLCOST, STDL v1.39.0)
// a plain ST's CPU copies a window on its groups in 20.7ms and one off
// them in 80-164ms; a BLiTTER takes any x in about 17.5ms, and a TT's
// 68030 4.2-10.9ms.
static bool vl_stdl_copyPresent;
static int vl_stdl_copyStep;
// Set where the 1-pixel step rests on the BLiTTER (a 68000 with one).
// STDL hands the BLiTTER nothing above the top of ST RAM, so the page it
// copies from has to be in ST RAM (VL_STDL_PlaceInStRam), or the window
// steps by 16.
static bool vl_stdl_copyByBlitter;

// Set by present when a page flip has been requested: the page we are
// about to draw into may still be on screen until STDL has programmed
// the new window, so the first write to the front buffer waits for it.
static bool vl_stdl_flipPending;

#ifdef CK_STDL_PROFILE
#define VL_STDL_COUNTBLIT() (vl_stdl_blits++)
#else
#define VL_STDL_COUNTBLIT() ((void)0)
#endif

#ifdef CK_STDL_PROFILE
// Frame-rate and blit-count trace.
//
// STDL_GetTicks is milliseconds; it and STDL_GetHz200 are the same
// counter (GetTicks is (hz200 - base) * 5), and neither is affected by
// an emulator's fast-forward. Milliseconds are used here only because
// the arithmetic is harder to get wrong: a 200Hz tick is 5ms, so a rate
// computed from a tick delta as though it were seconds reads five times
// high. That error is believed to be why this port was thought to run
// at 28fps when it ran at 6.
//
// Two guards against believing a wrong number. The game clock is
// printed beside the frame rate: it is 70Hz by design, so any error in
// the time scale shows up there immediately. And the blit count is a
// plain integer that no clock can distort - a frame claiming 200ms
// while issuing four blits says the cost is not where you think.
uint32_t vl_stdl_blits;
uint32_t vl_stdl_fast, vl_stdl_slow;
#endif



#ifdef CK_STDL_PROFILE
// Per-frame record for the profile log, kept in memory and written out
// between demos (VL_STDL_FrameDump), as a log write in the middle of play
// would itself be the biggest hitch in it. Times are STDL_GetHz38400
// counts (26us).
typedef struct VL_STDL_FrameRec
{
	uint32_t present;  // when VL_Present was called
	uint32_t ticsDone; // when the refresh manager's tic wait ended
	uint16_t vbl;      // _frclock at the present
	uint16_t flipWait; // spent waiting for the last flip, this frame
	int16_t sx, sy;    // scroll asked for
	uint8_t tics;      // tics the next frame's logic advances by
	uint8_t ntiles;    // tiles copied to the page this frame
	uint8_t moves;     // pages copied back across their slack
	uint8_t pad;
	uint16_t ph[11];   // the refresh manager's phases (id_rf.c RF_PH)
	uint16_t paceWait; // spent holding the frame back (VL_STDL_PaceFrame)
} VL_STDL_FrameRec;
#define VL_STDL_FRAMES 1024
static VL_STDL_FrameRec vl_stdl_frames[VL_STDL_FRAMES];
static int vl_stdl_nFrames;
static uint32_t vl_stdl_flipWaitAcc;
static uint8_t vl_stdl_movesAcc;
static uint32_t vl_stdl_paceWaitAcc;
#endif

#ifdef CK_STDL_PROFILE
// Detectors for what would show as a broken picture, counted for the
// profile log's GLITCH line: drawing calls made while the Shifter was
// fetching from the page drawn into, pages moved while it was fetching
// from them, and flips that took more than one VBL to land.
uint32_t vl_stdl_drawnShown, vl_stdl_movedShown, vl_stdl_longFlips;
extern uint32_t sd_stdl_lateVbls, sd_stdl_vbls;

// The Shifter's video counter: the address it fetches from next.
static inline uint32_t VL_STDL_VideoCounter(void)
{
	volatile uint8_t *vc = (volatile uint8_t *)0xFFFF8205UL;
	return ((uint32_t)vc[0] << 16) | ((uint32_t)vc[2] << 8) | vc[4];
}

// Whether the Shifter is fetching from these bytes.
static inline bool VL_STDL_OnScreen(const uint8_t *from, uint32_t bytes)
{
	uint32_t vc = VL_STDL_VideoCounter();
	uint32_t lo = (uint32_t)(uintptr_t)from & 0xFFFFFFUL;
	return vc >= lo && vc < lo + bytes;
}
#endif

static void VL_STDL_WaitFlip(void)
{
#ifdef CK_STDL_PROFILE
	uint32_t t0 = STDL_GetHz38400();
	int waits = 0;
#endif
	while (STDL_ScrollWindowPending())
	{
		STDL_WaitVBL();
#ifdef CK_STDL_PROFILE
		waits++;
#endif
	}
#ifdef CK_STDL_PROFILE
	if (waits > 1)
		vl_stdl_longFlips++;
#endif
	vl_stdl_flipPending = false;
#ifdef CK_STDL_PROFILE
	vl_stdl_flipWaitAcc += STDL_GetHz38400() - t0;
#endif
}

#ifdef CK_STDL_PROFILE
void VL_STDL_FrameNote(int tics, int ntiles, const uint32_t *ph)
{
	if (vl_stdl_nFrames == 0 || vl_stdl_nFrames > VL_STDL_FRAMES)
		return;
	VL_STDL_FrameRec *r = &vl_stdl_frames[vl_stdl_nFrames - 1];
	r->ticsDone = STDL_GetHz38400();
	r->tics = (uint8_t)(tics > 255 ? 255 : tics);
	r->ntiles = (uint8_t)(ntiles > 255 ? 255 : ntiles);
	for (int i = 0; i < 11; ++i)
		r->ph[i] = (uint16_t)(ph[i] > 65535 ? 65535 : ph[i]);
}

void VL_STDL_FrameDump(const char *what)
{
	int n = vl_stdl_nFrames > VL_STDL_FRAMES ? VL_STDL_FRAMES : vl_stdl_nFrames;
	if (!what)
	{
		// Start again (a demo is starting).
		vl_stdl_nFrames = 0;
		return;
	}
	CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "FRAMES %s: %d (vbl present ticsdone flipwait tics ntiles moves sx sy ph0-10 pacewait)\n", what, n);
	for (int i = 0; i < n; ++i)
	{
		VL_STDL_FrameRec *r = &vl_stdl_frames[i];
		CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "FRM %u %lu %lu %u %u %u %u %d %d %u %u %u %u %u %u %u %u %u %u %u %u\n",
			(unsigned)r->vbl, (unsigned long)r->present, (unsigned long)r->ticsDone,
			(unsigned)r->flipWait, (unsigned)r->tics, (unsigned)r->ntiles, (unsigned)r->moves,
			(int)r->sx, (int)r->sy,
			r->ph[0], r->ph[1], r->ph[2], r->ph[3], r->ph[4], r->ph[5], r->ph[6], r->ph[7], r->ph[8], r->ph[9], r->ph[10],
			(unsigned)r->paceWait);
	}
	vl_stdl_nFrames = 0;
}
#endif

#ifdef CK_STDL_PROFILE
// A hash of every page of a surface, for the profile log: demos are
// deterministic in frames, so two builds that draw the same pixels log
// the same hashes, and a drawing change that should not change them
// can be checked against the build before it.
uint32_t VL_STDL_HashPages(void *surface)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)surface;
	uint32_t h = 5381;
	// The page just presented, which is whole. The other still has the
	// last scroll's edge to redraw, and what is there until then is
	// whatever the memory it scrolled onto held.
	int p = surf->pages == 2 ? (surf->activePage ^ 1) : 0;
	const uint32_t *l = (const uint32_t *)surf->page[p]->pixels;
	uint32_t n = ((uint32_t)surf->stride * (uint32_t)surf->h) >> 2;
	while (n--)
		h = (h << 5) + h + *l++;
	return h;
}
#endif

// Called before writing to a surface.
static inline void VL_STDL_Writable(VL_STDL_Surface *surf)
{
	if (surf->use == VL_SurfaceUsage_FrontBuffer && vl_stdl_flipPending)
		VL_STDL_WaitFlip();
#ifdef CK_STDL_PROFILE
	if (surf->use == VL_SurfaceUsage_FrontBuffer && surf->pages == 2
		&& VL_STDL_OnScreen(surf->page[surf->activePage]->pixels, (uint32_t)surf->stride * (uint32_t)surf->h))
		vl_stdl_drawnShown++;
#endif
}

// The page drawing goes to (the DOS backend's activePage ? data2 : data).
static inline STDL_Surface *VL_STDL_Target(VL_STDL_Surface *surf)
{
	return surf->page[surf->use == VL_SurfaceUsage_FrontBuffer ? surf->activePage : 0];
}

// The page on screen.
static inline int VL_STDL_ShownPage(VL_STDL_Surface *surf)
{
	return surf->activePage ^ 1;
}

// ===================================================================
// Format conversion (contract in id_vl_stdl.h)
// ===================================================================

void VL_STDL_ConvertUnmasked(const uint8_t *src, uint8_t *dst, int bw, int h)
{
	int groups = (bw + 1) >> 1;
	int planeSize = bw * h;
	uint16_t *d = (uint16_t *)dst;
	for (int row = 0; row < h; ++row)
	{
		const uint8_t *s = src + row * bw;
		for (int g = 0; g < groups; ++g)
		{
			int b = g * 2;
			bool full = (b + 1 < bw);
			for (int p = 0; p < 4; ++p)
			{
				const uint8_t *sp = s + p * planeSize + b;
				*d++ = (uint16_t)((sp[0] << 8) | (full ? sp[1] : 0));
			}
		}
	}
}

void VL_STDL_ConvertMasked(const uint8_t *src, uint8_t *dst, int bw, int h)
{
	int groups = (bw + 1) >> 1;
	int planeSize = bw * h;
	uint16_t *d = (uint16_t *)dst;
	for (int row = 0; row < h; ++row)
	{
		const uint8_t *s = src + row * bw;
		for (int g = 0; g < groups; ++g)
		{
			int b = g * 2;
			bool full = (b + 1 < bw);
			// The mask plane comes first in EGA masked data too.
			*d++ = (uint16_t)((s[b] << 8) | (full ? s[b + 1] : 0xFF));
			for (int p = 1; p < 5; ++p)
			{
				const uint8_t *sp = s + p * planeSize + b;
				*d++ = (uint16_t)((sp[0] << 8) | (full ? sp[1] : 0));
			}
		}
	}
}

void VL_STDL_ShiftSprite(const uint8_t *src, uint8_t *dst, int bw, int h, int px)
{
	VL_STDL_ShiftSpriteRows(src, dst, bw, px, 0, h);
}

void VL_STDL_ShiftSpriteRows(const uint8_t *src, uint8_t *dst, int bw, int px, int row0, int rows)
{
	int sgroups = (bw + 1) >> 1;
	// One group more than the source, always. A shift of up to 15 pixels
	// pushes the content into the next group; (bw + 2) >> 1 gave that for
	// an even byte width but not an odd one, which was fine while shifts
	// stopped at 6 pixels and is not now.
	int dgroups = sgroups + 1;
	const uint16_t *s = (const uint16_t *)src + row0 * sgroups * 5;
	uint16_t *d = (uint16_t *)dst + row0 * dgroups * 5;

	// Each destination word is a 32-bit window over two source words
	// shifted right by px; beyond the source, masks read as all-preserve
	// and planes as zero. The row is walked word by word with a carried
	// previous word, one 32-bit shift per word, no per-word tests.
	for (int row = 0; row < rows; ++row)
	{
		const uint16_t *sp = s;
		uint16_t m = 0xFFFF, p0 = 0, p1 = 0, p2 = 0, p3 = 0;
		for (int g = 0; g < dgroups; ++g)
		{
			uint16_t cm = 0xFFFF, c0 = 0, c1 = 0, c2 = 0, c3 = 0;
			if (g < sgroups)
			{
				cm = sp[0];
				c0 = sp[1];
				c1 = sp[2];
				c2 = sp[3];
				c3 = sp[4];
				sp += 5;
			}
			d[0] = (uint16_t)((((uint32_t)m << 16) | cm) >> px);
			d[1] = (uint16_t)((((uint32_t)p0 << 16) | c0) >> px);
			d[2] = (uint16_t)((((uint32_t)p1 << 16) | c1) >> px);
			d[3] = (uint16_t)((((uint32_t)p2 << 16) | c2) >> px);
			d[4] = (uint16_t)((((uint32_t)p3 << 16) | c3) >> px);
			d += 5;
			m = cm;
			p0 = c0;
			p1 = c1;
			p2 = c2;
			p3 = c3;
		}
		s += sgroups * 5;
	}
}

void VL_STDL_ExtractPlane(const uint8_t *src, uint8_t *dst, int bw, int h, int plane)
{
	int groups = (bw + 1) >> 1;
	const uint16_t *s = (const uint16_t *)src;
	for (int row = 0; row < h; ++row)
	{
		for (int b = 0; b < bw; ++b)
		{
			uint16_t word = s[(b >> 1) * 4 + plane];
			*dst++ = (b & 1) ? (uint8_t)word : (uint8_t)(word >> 8);
		}
		s += groups * 4;
	}
}

void VL_STDL_PokeTile8(uint8_t *sprite, int bw, int col, int row, const uint8_t *tile)
{
	int groups = (bw + 1) >> 1;
	int half = col & 1;
	for (int r = 0; r < 8; ++r)
	{
		uint8_t *g = sprite + ((row + r) * groups + (col >> 1)) * 10 + half;
		g[0] = 0; // opaque
		g[2] = tile[r];
		g[4] = tile[8 + r];
		g[6] = tile[16 + r];
		g[8] = tile[24 + r];
	}
}

// ===================================================================
// Backend: mode and surfaces
// ===================================================================

static const char *VL_STDL_MachineName(const STDL_MachineInfo *mi)
{
	if (!mi)
		return "unknown";
	if (mi->is_tt)
		return "TT";
	if (mi->is_falcon)
		return "Falcon";
	if (mi->is_megaste)
		return "Mega STE";
	if (mi->is_ste)
		return "STE";
	return "ST";
}

static void VL_STDL_SetVideoMode(int mode)
{
	if (mode == 0xD)
	{
		if (STDL_Init(STDL_INIT_VIDEO | STDL_INIT_JOYSTICK) < 0)
			QuitF("STDL_Init failed: %s", STDL_GetError());
		const STDL_MachineInfo *mi = STDL_GetMachineInfo();
		// Without the STE's scroll registers, present copies. A third
		// page lets a frame longer than a VBL start drawing at once
		// rather than wait for the flip (STDL_Flip); without the 32K of
		// ST RAM for it STDL double-buffers and the log says so.
		vl_stdl_copyPresent = !STDL_HasHwScroll();
		vl_stdl_copyStep = (mi && (mi->has_blitter || mi->cpu >= 20)) ? 1 : 16;
		vl_stdl_copyByBlitter = vl_stdl_copyPresent && mi && mi->has_blitter && mi->cpu < 20;
#ifdef VL_STDL_TEST_STRAM
		// Hatari cannot give a 68000 alt-RAM, so the test runs the move
		// on its TT, whose heap is in TT-RAM (--ttram).
		vl_stdl_copyByBlitter = vl_stdl_copyPresent;
#endif
		vl_stdl_screen = STDL_SetVideoMode(320, 200, 4, vl_stdl_copyPresent ? STDL_TRIPLEBUF : 0);
		if (!vl_stdl_screen)
			QuitF("STDL_SetVideoMode failed: %s", STDL_GetError());
		// Printed from the machine, not inferred. If smooth scrolling
		// misbehaves on real hardware the first question is whether the
		// library declined or the hardware disagreed, and those have
		// different fixes.
		// Which machine, recorded next to the scroll evidence. On a
		// Mega STE a near-full fine-offset mask with stuck scrolling
		// has a third suspect that does not exist on a plain STE: the
		// 16MHz cache shifts instruction timing against hardware that
		// does not care about the CPU clock. Knowing which machine
		// produced a log is impossible to recover afterwards.
		CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "VL_STDL: build %s\n", CK_BUILD_ID);
		if (vl_stdl_copyPresent)
			CK_Cross_LogMessage(CK_LOG_MSG_NORMAL,
				"VL_STDL: no hardware scroll, presenting by copy in %spx steps, %s-buffered; machine %s, blitter %s, cpu %u, _MCH 0x%08lX\n",
				vl_stdl_copyStep == 1 ? "1" : "16",
				(vl_stdl_screen->flags & STDL_TRIPLEBUF) ? "triple" : "double",
				VL_STDL_MachineName(mi),
				mi ? (mi->has_blitter ? "yes" : "no") : "unknown",
				mi ? (unsigned)mi->cpu : 0u,
				mi ? (unsigned long)mi->mch_cookie : 0UL);
		else
			CK_Cross_LogMessage(CK_LOG_MSG_NORMAL,
				"VL_STDL: hardware scroll available, machine %s, blitter %s, _MCH 0x%08lX\n",
				VL_STDL_MachineName(mi),
				mi ? (mi->has_blitter ? "yes" : "no") : "unknown",
				mi ? (unsigned long)mi->mch_cookie : 0UL);
	}
	else
	{
		STDL_ResetScrollWindow();
		STDL_Quit();
		vl_stdl_screen = 0;
	}
}

static long VL_STDL_ReadPhystop(void)
{
	return *(volatile long *)0x42EL;
}

// Whether [p, p + bytes) is below phystop, the top of ST RAM.
static bool VL_STDL_InStRam(const void *p, size_t bytes)
{
	unsigned long top = (unsigned long)Supexec(VL_STDL_ReadPhystop);
	return (unsigned long)p + bytes <= top;
}

// A block of ST RAM, or NULL, as STDL's own stdl_stram_alloc gets one:
// Mxalloc mode 0, which arrived with GEMDOS 0.19 (TOS 1.04; nothing
// older has alt-RAM to avoid), and the block checked against phystop
// rather than trusted, as the mode is only a request.
static uint8_t *VL_STDL_AllocStRam(size_t bytes)
{
#if defined(VL_STDL_TEST_STRAM) && VL_STDL_TEST_STRAM == 2
	// The test of the fallback: as if no ST RAM were left.
	return NULL;
#endif
	if (Sversion() < 0x1900)
		return NULL;
	long p = Mxalloc((long)bytes, 0);
	if (p <= 0)
		return NULL;
	if (!VL_STDL_InStRam((const void *)p, bytes))
	{
		Mfree(p);
		return NULL;
	}
	return (uint8_t *)p;
}

// Puts block p of the front buffer in ST RAM if malloc did not, and says
// whether it is there. KEEN.TOS mallocs from alt-RAM on a machine that has
// some (prgflags 0x7), and two readers of the front buffer can see only ST
// RAM: the STE's Shifter, which shows the hardware-scroll pages (in alt-RAM
// it would show whatever ST RAM sits at the aliased address), and the
// BLiTTER, which STDL refuses anything above phystop (the copy then goes
// to the CPU, 80-164ms a frame off the 16-pixel groups). A machine without
// alt-RAM keeps malloc's block as it was.
static bool VL_STDL_PlaceInStRam(VL_STDL_Surface *surf, int p, size_t bytes)
{
	bool inStRam = VL_STDL_InStRam(surf->block[p], bytes);
#if defined(VL_STDL_TEST_STRAM) && VL_STDL_TEST_STRAM == 3
	// The test of the move on an ST or an STE, which Hatari cannot give
	// alt-RAM: every block malloc gives is taken to be in it.
	inStRam = false;
#endif
	const char *where = "in ST RAM";
	if (!inStRam)
	{
		uint8_t *st = VL_STDL_AllocStRam(bytes);
		if (st)
		{
			free(surf->block[p]);
			surf->block[p] = st;
			surf->stRam[p] = true;
			inStRam = true;
			where = "moved from alt-RAM to ST RAM";
		}
		else
			where = "in alt-RAM, with no ST RAM for it";
	}
	static const char *lastWhere = NULL;
#ifdef VL_STDL_TEST_STRAM
	lastWhere = NULL; // every placement, as the attract loop makes two a cycle
#endif
	if (where != lastWhere)
		CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "VL_STDL: screen page at 0x%08lX, %s\n",
			(unsigned long)surf->block[p], where);
	lastWhere = where;
	return inStRam;
}

static void *VL_STDL_CreateSurface(int w, int h, VL_SurfaceUsage usage)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)calloc(1, sizeof(VL_STDL_Surface));
	if (!surf)
		Quit("VL_STDL_CreateSurface: out of memory");
	surf->use = usage;
	surf->w = w;
	surf->h = h;
	surf->groups = (w + 15) >> 4;
	surf->stride = surf->groups * 8;
	surf->pages = (usage == VL_SurfaceUsage_FrontBuffer && !vl_stdl_copyPresent) ? 2 : 1;

	if (!vl_stdl_slack)
	{
		long freeK = (Sversion() < 0x1900 ? (long)Malloc(-1) : (long)Mxalloc(-1, 0) + (long)Mxalloc(-1, 1)) / 1024;
		vl_stdl_slack = VL_STDL_SLACK_MIN;
		if (freeK > VL_STDL_SLACK_FREE_K)
			vl_stdl_slack += ((freeK - VL_STDL_SLACK_FREE_K) * (1024 / 6)) & ~15L;
		if (vl_stdl_slack > VL_STDL_SLACK_MAX)
			vl_stdl_slack = VL_STDL_SLACK_MAX;
#if defined(CK_STDL_PROFILE) && CK_STDL_PROFILE == 3
		// A test build: so little that pages are copied back all the time.
		vl_stdl_slack = 2 * 16 * 168;
#endif
		CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "VL_STDL: %ldK free, %ldK of scroll slack a side\n", freeK, vl_stdl_slack / 1024);
	}

	if (usage == VL_SurfaceUsage_FrontBuffer)
	{
		size_t pageBytes = (size_t)surf->stride * h;
		for (int p = 0; p < surf->pages; ++p)
		{
			// The block is a whole page plus slack and margin either
			// side, aligned to a group so drifted pointers stay group
			// aligned.
			size_t blockBytes = pageBytes + 2 * VL_STDL_SLACK + 2 * VL_STDL_MARGIN + 16;
			surf->block[p] = (uint8_t *)malloc(blockBytes);
			if (!surf->block[p])
				Quit("VL_STDL_CreateSurface: out of memory for a screen page");
			if (!vl_stdl_copyPresent)
			{
				if (!VL_STDL_PlaceInStRam(surf, p, blockBytes))
					Quit("Sorry, there is not enough ST RAM free for the screen.");
			}
			else if (vl_stdl_copyByBlitter)
				vl_stdl_copyStep = VL_STDL_PlaceInStRam(surf, p, blockBytes) ? 1 : 16;
			memset(surf->block[p], 0, blockBytes);
			surf->lo[p] = (uint8_t *)(((uintptr_t)surf->block[p] + 7) & ~(uintptr_t)7) + VL_STDL_MARGIN;
			surf->page[p] = STDL_CreateSurfaceFrom(surf->lo[p] + VL_STDL_SLACK, w, h, surf->stride, NULL, 0);
			if (!surf->page[p])
				QuitF("VL_STDL_CreateSurface: %s", STDL_GetError());
		}
	}
	else if (usage == VL_SurfaceUsage_FrameBuffer)
	{
		// A surface the engine scrolls. It does that by asking us to copy
		// the surface onto itself, 37KB of memory traffic per tile of
		// scroll and bandwidth-bound, so this one gets the same slack the
		// screen pages have and the copy becomes a move of the origin.
		// Keyed off the declared usage rather than the dimensions, so
		// same-sized surfaces that are never scrolled pay nothing.
		size_t pageBytes = (size_t)surf->stride * h;
		size_t blockBytes = pageBytes + 2 * VL_STDL_SLACK + 16;
		surf->block[0] = (uint8_t *)malloc(blockBytes);
		if (!surf->block[0])
			Quit("VL_STDL_CreateSurface: out of memory for a scroll buffer");
		memset(surf->block[0], 0, blockBytes);
		surf->lo[0] = (uint8_t *)(((uintptr_t)surf->block[0] + 7) & ~(uintptr_t)7);
		surf->page[0] = STDL_CreateSurfaceFrom(surf->lo[0] + VL_STDL_SLACK, w, h, surf->stride, NULL, 0);
		if (!surf->page[0])
			QuitF("VL_STDL_CreateSurface: %s", STDL_GetError());
		surf->canDrift = true;
		surf->inset = 2 * 16 * (long)surf->stride;
		if (surf->inset * 4 > VL_STDL_SLACK)
			surf->inset = 0;
	}
	else
	{
		surf->page[0] = STDL_CreateSurface(w, h);
		if (!surf->page[0])
			QuitF("VL_STDL_CreateSurface: %s", STDL_GetError());
	}
	return surf;
}

static void VL_STDL_DestroySurface(void *surface)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)surface;
	if (surf->use == VL_SurfaceUsage_FrontBuffer)
	{
		// The display may still point into these pages.
		STDL_ResetScrollWindow();
		vl_stdl_flipPending = false;
	}
	for (int p = 0; p < 2; ++p)
	{
		if (surf->page[p])
			STDL_FreeSurface(surf->page[p]);
		if (surf->stRam[p])
			Mfree(surf->block[p]);
		else
			free(surf->block[p]);
	}
	free(surf);
}

static long VL_STDL_GetSurfaceMemUse(void *surface)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)surface;
	long page = (long)surf->stride * surf->h;
	if (surf->use == VL_SurfaceUsage_FrontBuffer)
		return surf->pages * (page + 2 * VL_STDL_SLACK + 2 * VL_STDL_MARGIN);
	return surf->canDrift ? page + 2 * VL_STDL_SLACK : page;
}

static void VL_STDL_GetSurfaceDimensions(void *surface, int *w, int *h)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)surface;
	if (w)
		*w = surf->w;
	if (h)
		*h = surf->h;
}

static void VL_STDL_RefreshPaletteAndBorderColor(void *screen)
{
	STDL_Colour cols[16];
	(void)screen;
	if (!vl_stdl_screen)
		return;
	for (int i = 0; i < 16; ++i)
	{
		uint8_t ega = vl_emuegavgaadapter.palette[i] & 15;
		cols[i].r = VL_EGARGBColorTable[ega][0];
		cols[i].g = VL_EGARGBColorTable[ega][1];
		cols[i].b = VL_EGARGBColorTable[ega][2];
		cols[i].unused = 0;
	}
	// The ST's border is always colour 0; Keen's border colour is cosmetic.
	STDL_SetColours(vl_stdl_screen, cols, 0, 16);
}

static int VL_STDL_SurfacePGet(void *surface, int x, int y)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)surface;
	STDL_Surface *s = VL_STDL_Target(surf);
	if (x < 0 || y < 0 || x >= surf->w || y >= surf->h)
		return 0;
	const uint16_t *g = (const uint16_t *)(s->pixels + (uint32_t)((uint16_t)y * (uint16_t)surf->stride) + (x >> 4) * 8);
	int bit = 15 - (x & 15);
	return ((g[0] >> bit) & 1) | (((g[1] >> bit) & 1) << 1) | (((g[2] >> bit) & 1) << 2) | (((g[3] >> bit) & 1) << 3);
}

// ===================================================================
// Rectangles
// ===================================================================

static void VL_STDL_SurfaceRect(void *dst_surface, int x, int y, int w, int h, int colour)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)dst_surface;
	STDL_Surface *s = VL_STDL_Target(surf);
	STDL_Rect r;
	VL_STDL_Writable(surf);

	// The fizzle fade and the Star Wars scroller plot single pixels.
	if (w == 1 && h == 1)
	{
		if (x < 0 || y < 0 || x >= surf->w || y >= surf->h)
			return;
		uint16_t *g = (uint16_t *)(s->pixels + (uint32_t)((uint16_t)y * (uint16_t)surf->stride) + (x >> 4) * 8);
		uint16_t bit = (uint16_t)(0x8000 >> (x & 15));
		for (int p = 0; p < 4; ++p)
		{
			if (colour & (1 << p))
				g[p] |= bit;
			else
				g[p] &= (uint16_t)~bit;
		}
		return;
	}
	r.x = (int16_t)x;
	r.y = (int16_t)y;
	r.w = (uint16_t)w;
	r.h = (uint16_t)h;
	STDL_FillRect(s, &r, (uint8_t)(colour & 15));
}

static void VL_STDL_SurfaceRect_PM(void *dst_surface, int x, int y, int w, int h, int colour, int mapmask)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)dst_surface;
	STDL_Surface *s = VL_STDL_Target(surf);
	VL_STDL_Writable(surf);

	mapmask &= 0xF;
	colour &= mapmask;

	// Clip.
	if (x < 0)
	{
		w += x;
		x = 0;
	}
	if (y < 0)
	{
		h += y;
		y = 0;
	}
	if (x + w > surf->w)
		w = surf->w - x;
	if (y + h > surf->h)
		h = surf->h - y;
	if (w <= 0 || h <= 0)
		return;

	int g0 = x >> 4, g1 = (x + w - 1) >> 4;
	uint16_t lm = (uint16_t)(0xFFFF >> (x & 15));
	uint16_t rm = (uint16_t)(0xFFFF << (15 - ((x + w - 1) & 15)));
	if (g0 == g1)
		lm &= rm;

	uint8_t *row = s->pixels + (uint32_t)((uint16_t)y * (uint16_t)surf->stride) + g0 * 8;
	for (int _y = 0; _y < h; ++_y, row += surf->stride)
	{
		uint16_t *g = (uint16_t *)row;
		for (int gi = g0; gi <= g1; ++gi, g += 4)
		{
			uint16_t cover = (gi == g0) ? lm : (gi == g1) ? rm : 0xFFFF;
			for (int p = 0; p < 4; ++p)
			{
				if (!(mapmask & (1 << p)))
					continue;
				if (colour & (1 << p))
					g[p] |= cover;
				else
					g[p] &= (uint16_t)~cover;
			}
		}
	}
}

// ===================================================================
// Surface copies
// ===================================================================

// id_vl_stdl_s.S: rows of up to VL_STDL_COPY_MAX longs.
#define VL_STDL_COPY_MAX 48
extern void vl_stdl_copy_rows(uint8_t *dst, long dstStride, const uint8_t *src, long srcStride,
	long longs, long rows);
// id_vl_stdl_s.S: rows of whole masked groups onto whole groups.
extern void vl_stdl_masked_rows(uint8_t *dst, long dstStride, const uint16_t *src, long srcStride,
	long groups, long rows);
// id_vl_stdl_s.S: a 16x16 tile, 8 bytes a row.
extern void vl_stdl_copy16(uint8_t *dst, long dstStride, const uint8_t *src, long srcStride);
// id_vl_stdl_s.S: a run of unmasked 16x16 tiles onto a surface.
extern void vl_stdl_tile_run(uint8_t *dst, long stride, long step, const void *const *src, long n);
// id_vl_stdl_s.S: 16x16 tiles between surfaces of one stride.
extern void vl_stdl_copy_tiles(uint8_t *dst, const uint8_t *src, long stride, const long *off, long n);

#if defined(CK_STDL_PROFILE) && CK_STDL_PROFILE == 2
// The assembler's C twins: a profiling build with CK_STDL_PROFILE=2 draws
// through these, and its page hashes (id_rf.c) must match the
// assembler's build frame for frame.
static void vl_stdl_copy_rows_c(uint8_t *dst, long dstStride, const uint8_t *src, long srcStride,
	long longs, long rows)
{
	while (rows--)
	{
		const uint32_t *sl = (const uint32_t *)src;
		uint32_t *dl = (uint32_t *)dst;
		for (long i = 0; i < longs; ++i)
			*dl++ = *sl++;
		src += srcStride;
		dst += dstStride;
	}
}

static void vl_stdl_masked_rows_c(uint8_t *dst, long dstStride, const uint16_t *src, long srcStride,
	long groups, long rows)
{
	while (rows--)
	{
		uint16_t *d = (uint16_t *)dst;
		const uint16_t *sp = src;
		for (long j = 0; j < groups; ++j, d += 4, sp += 5)
		{
			uint16_t m = sp[0];
			if (m == 0xFFFF)
				continue;
			d[0] = (uint16_t)((d[0] & m) | sp[1]);
			d[1] = (uint16_t)((d[1] & m) | sp[2]);
			d[2] = (uint16_t)((d[2] & m) | sp[3]);
			d[3] = (uint16_t)((d[3] & m) | sp[4]);
		}
		src = (const uint16_t *)((const uint8_t *)src + srcStride);
		dst += dstStride;
	}
}
static void vl_stdl_copy16_c(uint8_t *dst, long dstStride, const uint8_t *src, long srcStride)
{
	vl_stdl_copy_rows_c(dst, dstStride, src, srcStride, 2, 16);
}
static void vl_stdl_tile_run_c(uint8_t *dst, long stride, long step, const void *const *src, long n)
{
	for (long i = 0; i < n; ++i, dst += step)
		vl_stdl_copy_rows_c(dst, stride, (const uint8_t *)src[i], 8, 2, 16);
}

static void vl_stdl_copy_tiles_c(uint8_t *dst, const uint8_t *src, long stride, const long *off, long n)
{
	for (long i = 0; i < n; ++i)
		vl_stdl_copy_rows_c(dst + off[i], stride, src + off[i], stride, 2, 16);
}
#define vl_stdl_copy_rows vl_stdl_copy_rows_c
#define vl_stdl_masked_rows vl_stdl_masked_rows_c
#define vl_stdl_copy16 vl_stdl_copy16_c
#define vl_stdl_tile_run vl_stdl_tile_run_c
#define vl_stdl_copy_tiles vl_stdl_copy_tiles_c
#endif

static void VL_STDL_SurfaceToSurface(void *src_surface, void *dst_surface, int x, int y, int sx, int sy, int sw, int sh)
{
	VL_STDL_COUNTBLIT();
	VL_STDL_Surface *src = (VL_STDL_Surface *)src_surface;
	VL_STDL_Surface *dst = (VL_STDL_Surface *)dst_surface;
	STDL_Rect srect, drect;
	VL_STDL_Writable(dst);

	srect.x = (int16_t)sx;
	srect.y = (int16_t)sy;
	srect.w = (uint16_t)sw;
	srect.h = (uint16_t)sh;
	drect.x = (int16_t)x;
	drect.y = (int16_t)y;
	drect.w = 0;
	drect.h = 0;
	// The dirty-tile refresh copies 16x16 blocks between two of our own
	// group-aligned, maskless surfaces, dozens of times a frame. That
	// case is a straight run of long moves, but going through
	// STDL_BlitSurface costs a fixed ~0.23ms of clipping and dispatch on
	// a Mega STE plus a memcpy call for each 8-byte row, which together
	// are five times the cost of the copy itself. Measured: 0.86ms per
	// 16x16 tile through the library, and the rows are only 8 bytes, so
	// the per-row call overhead dominates. Do it directly.
	STDL_Surface *ss = VL_STDL_Target(src);
	STDL_Surface *ds = VL_STDL_Target(dst);
	if (((sx | x) & 15) == 0 && (sw & 15) == 0
		&& ss->mask == NULL && ds->mask == NULL
		&& sx >= 0 && sy >= 0 && x >= 0 && y >= 0
		&& sx + sw <= ss->w && x + sw <= ds->w
		&& sy + sh <= ss->h && y + sh <= ds->h)
	{
#ifdef CK_STDL_PROFILE
		vl_stdl_fast++;
#endif
		int rowBytes = (sw >> 4) * 8;
		const uint8_t *sp = ss->pixels + (uint32_t)((uint16_t)sy * (uint16_t)ss->stride) + (sx >> 4) * 8;
		uint8_t *dp = ds->pixels + (uint32_t)((uint16_t)y * (uint16_t)ds->stride) + (x >> 4) * 8;
		if (rowBytes <= VL_STDL_COPY_MAX * 4)
		{
			vl_stdl_copy_rows(dp, ds->stride, sp, ss->stride, rowBytes >> 2, sh);
			return;
		}
		for (int row = 0; row < sh; ++row)
		{
			const uint32_t *sl = (const uint32_t *)sp;
			uint32_t *dl = (uint32_t *)dp;
			int longs = rowBytes >> 2;
			while (longs--)
				*dl++ = *sl++;
			sp += ss->stride;
			dp += ds->stride;
		}
		return;
	}

#ifdef CK_STDL_PROFILE
	vl_stdl_slow++;
#endif
	// Anything else - shifted, masked or clipped - goes through STDL.
	STDL_BlitSurface(ss, &srect, ds, &drect);
}

// Overlapping copy within one surface, used by the refresh manager to
// scroll its tile buffer by a tile. Coordinates round to groups.
// memmove for a page: the C library's goes a byte at a time where the
// destination overlaps the source from above, eight times a memcpy's
// time for 37K. In pieces no longer than the distance moved, none
// overlaps itself, and each is a memcpy.
static void VL_STDL_MovePage(uint8_t *to, const uint8_t *from, size_t bytes)
{
	if (to < from)
	{
		size_t step = (size_t)(from - to);
		while (bytes)
		{
			size_t n = bytes < step ? bytes : step;
			memcpy(to, from, n);
			to += n;
			from += n;
			bytes -= n;
		}
	}
	else if (to > from)
	{
		size_t step = (size_t)(to - from);
		while (bytes)
		{
			size_t n = bytes < step ? bytes : step;
			bytes -= n;
			memcpy(to + bytes, from + bytes, n);
		}
	}
}

static void VL_STDL_SurfaceToSelf(void *surface, int x, int y, int sx, int sy, int sw, int sh)
{
	VL_STDL_COUNTBLIT();
	VL_STDL_Surface *surf = (VL_STDL_Surface *)surface;
	STDL_Surface *s = VL_STDL_Target(surf);
	VL_STDL_Writable(surf);

	int dg = x >> 4, sg = sx >> 4;
	int ng = (sw + 15) >> 4;
	if (dg + ng > surf->groups)
		ng = surf->groups - dg;
	if (sg + ng > surf->groups)
		ng = surf->groups - sg;
	if (y + sh > surf->h)
		sh = surf->h - y;
	if (sy + sh > surf->h)
		sh = surf->h - sy;
	if (ng <= 0 || sh <= 0)
		return;

	// A whole-surface shift by one tile is how the refresh manager
	// scrolls the tile buffer. Moving the origin gives the identical
	// result - reading position p afterwards yields what was at
	// p + (src - dest) either way - without touching 37KB of memory.
	// The exposed edge holds stale pixels, exactly as the screen pages
	// do, and RFL_NewRowVert/Horz redraws it before anything reads it.
	if (surf->canDrift && sw >= surf->w - 16 && sh >= surf->h - 16
		&& (x == 0 || sx == 0) && (y == 0 || sy == 0))
	{
		ptrdiff_t shift = (ptrdiff_t)((sx >> 4) - (dg)) * 8
			+ (ptrdiff_t)(sy - y) * surf->stride;
		uint8_t *newBase = s->pixels + shift;
		uint8_t *lo = surf->lo[0] + surf->inset;
		uint8_t *hi = surf->lo[0] + 2 * VL_STDL_SLACK - surf->inset;

		if (newBase < lo || newBase > hi)
		{
			// Out of slack: put the page back at the far end and carry on.
			uint8_t *target = (shift < 0) ? hi : lo;
#ifdef CK_STDL_PROFILE
			vl_stdl_movesAcc++;
#endif
			VL_STDL_MovePage(target, s->pixels, (size_t)surf->stride * surf->h);
			newBase = target + shift;
		}
		s->pixels = newBase;
		return;
	}

	size_t rowBytes = (size_t)ng * 8;
	// Signed multiplies here on purpose: this is the cold fallback for
	// when the surface cannot drift, and unlike every other blit it has
	// no clamp making y non-negative, so the 16-bit form would be unsafe
	// for nothing - the fast path above never reaches this code.
	uint8_t *dbase = s->pixels + y * surf->stride + dg * 8;
	uint8_t *sbase = s->pixels + sy * surf->stride + sg * 8;

	if (dg == sg && ng == surf->groups)
	{
		// Whole rows: one move covers the block.
		memmove(dbase, sbase, (size_t)surf->stride * (sh - 1) + rowBytes);
		return;
	}
	if (y <= sy)
	{
		for (int _y = 0; _y < sh; ++_y)
			memmove(dbase + _y * surf->stride, sbase + _y * surf->stride, rowBytes);
	}
	else
	{
		for (int _y = sh - 1; _y >= 0; --_y)
			memmove(dbase + _y * surf->stride, sbase + _y * surf->stride, rowBytes);
	}
}

// ===================================================================
// Planar blits from converted chunks
// ===================================================================

// Source groups k = 0..ng-1 land on destination groups gx+k; at phase 8
// (x = 8 mod 16) the source is shifted right by a byte across the group
// boundaries, so destination groups gx..gx+ng each take the low byte of
// source group k-1 and the high byte of source group k.

// Unmasked converted source (4 words per group). tailKeep is the mask of
// destination bits to preserve in the last source group (0x00FF when the
// source width is an odd number of bytes).
static void VL_STDL_BlitUnmasked(VL_STDL_Surface *surf, const uint16_t *src, int x, int y, int ng, int h, uint16_t tailKeep)
{
	STDL_Surface *s = VL_STDL_Target(surf);
	int gx = x >> 4;

	// A whole 16x16 tile on a group boundary, fully on the surface: one
	// group of four plane words a row and nothing to clip, mask or
	// merge. This is how every background tile is rendered into the tile
	// buffer, and the general path below costs about sixty times the
	// data movement for it - with a dozen values live the compiler keeps
	// its row state on the stack and reloads it every row.
	if (ng == 1 && h == 16 && !(x & 15) && !tailKeep
		&& y >= 0 && y + 16 <= surf->h && gx >= 0 && gx < surf->groups)
	{
		uint8_t *drow = s->pixels + (uint32_t)((uint16_t)y * (uint16_t)surf->stride) + gx * 8;
		int stride = surf->stride;
		for (int row = 0; row < 16; ++row)
		{
			const uint32_t *sl = (const uint32_t *)src;
			uint32_t *dl = (uint32_t *)drow;
			dl[0] = sl[0];
			dl[1] = sl[1];
			src += 4;
			drow += stride;
		}
		return;
	}

	int phase8 = x & 8;
	int rowWords = ng * 4;

	// Vertical clip.
	int row0 = 0;
	if (y < 0)
	{
		row0 = -y;
		y = 0;
	}
	if (y + (h - row0) > surf->h)
		h = surf->h - y + row0;
	if (h <= row0)
		return;
	src += row0 * rowWords;

	// Destination group range this blit touches, clipped to the surface.
	int jEnd = gx + ng + (phase8 ? 1 : 0);
	int j0 = gx < 0 ? 0 : gx;
	int j1 = jEnd > surf->groups ? surf->groups : jEnd;
	if (j0 >= j1)
		return;

	uint8_t *drow = s->pixels + (uint32_t)((uint16_t)y * (uint16_t)surf->stride);
	for (int _y = row0; _y < h; ++_y, drow += surf->stride, src += rowWords)
	{
		if (!phase8)
		{
			uint16_t *d = (uint16_t *)drow + j0 * 4;
			const uint16_t *sp = src + (j0 - gx) * 4;
			for (int j = j0; j < j1; ++j, d += 4, sp += 4)
			{
				if (j == gx + ng - 1 && tailKeep)
				{
					uint16_t keep = tailKeep, vis = (uint16_t)~tailKeep;
					d[0] = (uint16_t)((d[0] & keep) | (sp[0] & vis));
					d[1] = (uint16_t)((d[1] & keep) | (sp[1] & vis));
					d[2] = (uint16_t)((d[2] & keep) | (sp[2] & vis));
					d[3] = (uint16_t)((d[3] & keep) | (sp[3] & vis));
				}
				else
				{
					d[0] = sp[0];
					d[1] = sp[1];
					d[2] = sp[2];
					d[3] = sp[3];
				}
			}
		}
		else
		{
			uint16_t *d = (uint16_t *)drow + j0 * 4;
			for (int j = j0; j < j1; ++j, d += 4)
			{
				int k = j - gx; // source group whose high byte lands here
				// Which destination bytes are covered by real source data.
				uint16_t keep = 0;
				if (k == 0)
					keep |= 0xFF00;
				if (k == ng)
					keep |= 0x00FF;
				if (k == ng && tailKeep)
					keep |= 0xFF00; // the padding byte of the last source group
				uint16_t vis = (uint16_t)~keep;
				const uint16_t *prev = (k > 0) ? src + (k - 1) * 4 : NULL;
				const uint16_t *cur = (k < ng) ? src + k * 4 : NULL;
				for (int p = 0; p < 4; ++p)
				{
					uint16_t v = (uint16_t)(((prev ? prev[p] : 0) << 8) | ((cur ? cur[p] : 0) >> 8));
					d[p] = (uint16_t)((d[p] & keep) | (v & vis));
				}
			}
		}
	}
}

// Masked converted source (5 words per group, mask first).
static void VL_STDL_BlitMasked(VL_STDL_Surface *surf, const uint16_t *src, int x, int y, int ng, int h)
{
	STDL_Surface *s = VL_STDL_Target(surf);
	int gx = x >> 4;

	// The same shortcut for a masked 16x16 tile: the foreground tiles
	// composited into the tile buffer, one group a row, nothing clipped.
	if (ng == 1 && h == 16 && !(x & 15)
		&& y >= 0 && y + 16 <= surf->h && gx >= 0 && gx < surf->groups)
	{
		uint8_t *drow = s->pixels + (uint32_t)((uint16_t)y * (uint16_t)surf->stride) + gx * 8;
		vl_stdl_masked_rows(drow, surf->stride, src, 10, 1, 16);
		return;
	}

	int phase8 = x & 8;
	int rowWords = ng * 5;

	int row0 = 0;
	if (y < 0)
	{
		row0 = -y;
		y = 0;
	}
	if (y + (h - row0) > surf->h)
		h = surf->h - y + row0;
	if (h <= row0)
		return;
	src += row0 * rowWords;

	int jEnd = gx + ng + (phase8 ? 1 : 0);
	int j0 = gx < 0 ? 0 : gx;
	int j1 = jEnd > surf->groups ? surf->groups : jEnd;
	if (j0 >= j1)
		return;

	uint8_t *drow = s->pixels + (uint32_t)((uint16_t)y * (uint16_t)surf->stride);
	if (!phase8)
	{
		vl_stdl_masked_rows(drow + j0 * 8, surf->stride, src + (j0 - gx) * 5, rowWords * 2, j1 - j0, h - row0);
		return;
	}
	for (int _y = row0; _y < h; ++_y, drow += surf->stride, src += rowWords)
	{
		uint16_t *d = (uint16_t *)drow + j0 * 4;
		{
			// Half-group phase: each destination group merges the tail of
			// one source group with the head of the next. Only the first
			// and last destination group can be missing a source, so they
			// are peeled off and the interior runs without a test - the
			// old form asked "is there a previous group" twice per plane
			// per group per row, which cost more than the merging.
			int kStart = j0 - gx;
			int kEnd = j1 - gx;
			int k = kStart;

			if (k == 0)
			{
				// No previous group: the tail reads as opaque mask, zero data.
				uint16_t m = (uint16_t)(0xFF00 | (src[0] >> 8));
				if (m != 0xFFFF)
				{
					d[0] = (uint16_t)((d[0] & m) | (uint16_t)(src[1] >> 8));
					d[1] = (uint16_t)((d[1] & m) | (uint16_t)(src[2] >> 8));
					d[2] = (uint16_t)((d[2] & m) | (uint16_t)(src[3] >> 8));
					d[3] = (uint16_t)((d[3] & m) | (uint16_t)(src[4] >> 8));
				}
				d += 4;
				k = 1;
			}
			{
				const uint16_t *prev = src + (k - 1) * 5;
				int kLast = (kEnd < ng) ? kEnd : ng;
				for (; k < kLast; ++k, d += 4, prev += 5)
				{
					const uint16_t *cur = prev + 5;
					uint16_t m = (uint16_t)((prev[0] << 8) | (cur[0] >> 8));
					if (m == 0xFFFF)
						continue;
					d[0] = (uint16_t)((d[0] & m) | (uint16_t)((prev[1] << 8) | (cur[1] >> 8)));
					d[1] = (uint16_t)((d[1] & m) | (uint16_t)((prev[2] << 8) | (cur[2] >> 8)));
					d[2] = (uint16_t)((d[2] & m) | (uint16_t)((prev[3] << 8) | (cur[3] >> 8)));
					d[3] = (uint16_t)((d[3] & m) | (uint16_t)((prev[4] << 8) | (cur[4] >> 8)));
				}
			}
			if (k < kEnd)
			{
				// Past the last source group: the head reads as opaque.
				const uint16_t *prev = src + (ng - 1) * 5;
				uint16_t m = (uint16_t)((prev[0] << 8) | 0x00FF);
				if (m != 0xFFFF)
				{
					d[0] = (uint16_t)((d[0] & m) | (uint16_t)(prev[1] << 8));
					d[1] = (uint16_t)((d[1] & m) | (uint16_t)(prev[2] << 8));
					d[2] = (uint16_t)((d[2] & m) | (uint16_t)(prev[3] << 8));
					d[3] = (uint16_t)((d[3] & m) | (uint16_t)(prev[4] << 8));
				}
			}
		}
	}
}

// 8x8 tiles stay in EGA format: 4 planes of 8 bytes (masked: mask first).
static void VL_STDL_BlitTile8(VL_STDL_Surface *surf, const uint8_t *src, int x, int y, bool masked)
{
	STDL_Surface *s = VL_STDL_Target(surf);
	int gx = x >> 4;
	int half = (x & 8) ? 1 : 0;
	if (gx < 0 || gx >= surf->groups)
		return;
	int row0 = 0, h = 8;
	if (y < 0)
	{
		row0 = -y;
		y = 0;
	}
	if (y + (h - row0) > surf->h)
		h = surf->h - y + row0;
	if (h <= row0)
		return;

	uint8_t *drow = s->pixels + (uint32_t)((uint16_t)y * (uint16_t)surf->stride) + gx * 8 + half;
	const uint8_t *m = masked ? src : NULL;
	const uint8_t *d0 = masked ? src + 8 : src;
	for (int r = row0; r < h; ++r, drow += surf->stride)
	{
		if (m)
		{
			uint8_t mb = m[r];
			drow[0] = (uint8_t)((drow[0] & mb) | d0[r]);
			drow[2] = (uint8_t)((drow[2] & mb) | d0[8 + r]);
			drow[4] = (uint8_t)((drow[4] & mb) | d0[16 + r]);
			drow[6] = (uint8_t)((drow[6] & mb) | d0[24 + r]);
		}
		else
		{
			drow[0] = d0[r];
			drow[2] = d0[8 + r];
			drow[4] = d0[16 + r];
			drow[6] = d0[24 + r];
		}
	}
}

static void VL_STDL_UnmaskedToSurface(void *src, void *dst_surface, int x, int y, int w, int h)
{
	VL_STDL_COUNTBLIT();
	VL_STDL_Surface *surf = (VL_STDL_Surface *)dst_surface;
	VL_STDL_Writable(surf);
	x &= ~7;
	if (w == 8 && h == 8)
	{
		VL_STDL_BlitTile8(surf, (const uint8_t *)src, x, y, false);
		return;
	}
	int bw = w >> 3;
	VL_STDL_BlitUnmasked(surf, (const uint16_t *)src, x, y, (bw + 1) >> 1, h, (bw & 1) ? 0x00FF : 0);
}

// Only some planes: used by the intro sequences, which write monochrome
// pictures into single planes. Rare, so it goes pixel-group by group.
static void VL_STDL_UnmaskedToSurface_PM(void *src, void *dst_surface, int x, int y, int w, int h, int mapmask)
{
	VL_STDL_COUNTBLIT();
	VL_STDL_Surface *surf = (VL_STDL_Surface *)dst_surface;
	STDL_Surface *s = VL_STDL_Target(surf);
	VL_STDL_Writable(surf);
	mapmask &= 0xF;
	if (mapmask == 0xF)
	{
		VL_STDL_UnmaskedToSurface(src, dst_surface, x, y, w, h);
		return;
	}
	x &= ~7;
	int bw = w >> 3;
	int ng = (bw + 1) >> 1;
	int gx = x >> 4;
	const uint16_t *sp = (const uint16_t *)src;
	for (int _y = 0; _y < h; ++_y)
	{
		int yy = y + _y;
		if (yy < 0 || yy >= surf->h)
		{
			sp += ng * 4;
			continue;
		}
		for (int k = 0; k < ng; ++k, sp += 4)
		{
			// Phase 8 is not needed by any caller of the plane-masked path.
			int j = gx + k;
			if (j < 0 || j >= surf->groups)
				continue;
			uint16_t vis = (k == ng - 1 && (bw & 1)) ? 0xFF00 : 0xFFFF;
			uint16_t *d = (uint16_t *)(s->pixels + yy * surf->stride + j * 8);
			for (int p = 0; p < 4; ++p)
				if (mapmask & (1 << p))
					d[p] = (uint16_t)((d[p] & ~vis) | (sp[p] & vis));
		}
	}
}

// "This is not the function you are looking for": copies the planes of a
// masked chunk without masking (id_vl.c). Nothing in Keen calls it.
static void VL_STDL_MaskedToSurface(void *src, void *dst_surface, int x, int y, int w, int h)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)dst_surface;
	STDL_Surface *s = VL_STDL_Target(surf);
	VL_STDL_Writable(surf);
	x &= ~7;
	int bw = w >> 3;
	int ng = (bw + 1) >> 1;
	int gx = x >> 4;
	const uint16_t *sp = (const uint16_t *)src;
	for (int _y = 0; _y < h; ++_y)
	{
		int yy = y + _y;
		for (int k = 0; k < ng; ++k, sp += 5)
		{
			int j = gx + k;
			if (yy < 0 || yy >= surf->h || j < 0 || j >= surf->groups)
				continue;
			uint16_t *d = (uint16_t *)(s->pixels + yy * surf->stride + j * 8);
			d[0] = sp[1];
			d[1] = sp[2];
			d[2] = sp[3];
			d[3] = sp[4];
		}
	}
}

static void VL_STDL_MaskedBlitToSurface(void *src, void *dst_surface, int x, int y, int w, int h)
{
	VL_STDL_COUNTBLIT();
	VL_STDL_Surface *surf = (VL_STDL_Surface *)dst_surface;
	VL_STDL_Writable(surf);
	x &= ~7;
	if (w == 8 && h == 8)
	{
		VL_STDL_BlitTile8(surf, (const uint8_t *)src, x, y, true);
		return;
	}
	VL_STDL_BlitMasked(surf, (const uint16_t *)src, x, y, ((w >> 3) + 1) >> 1, h);
}

// ===================================================================
// The refresh manager's 16x16 tiles (contract in id_vl_stdl.h)
// ===================================================================

// A tile at pixel (x, y) of a surface lies on whole groups and inside it.
static inline bool VL_STDL_TileFits(const VL_STDL_Surface *surf, int x, int y)
{
	return !(x & 15) && (unsigned)x < (unsigned)(surf->groups << 4)
		&& (unsigned)y <= (unsigned)(surf->h - 16);
}

static inline uint8_t *VL_STDL_TileAt(VL_STDL_Surface *surf, int x, int y)
{
	return VL_STDL_Target(surf)->pixels + (uint32_t)((uint16_t)y * (uint16_t)surf->stride) + (x >> 4) * 8;
}

void VL_STDL_TileRun(void *dst_surface, int x, int y, int dx, int dy,
	const void *const *bg, const void *const *fg, int n)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)dst_surface;
	if (n <= 0)
		return;
	VL_STDL_Writable(surf);
	uint8_t *pixels = VL_STDL_Target(surf)->pixels;
	long stride = surf->stride;

	// The usual run: every tile on the surface's groups, a background
	// for each and nothing over it (the scroll composites what has a
	// foreground). The tiles are a line, so the ends fitting is all of
	// them fitting.
	if (!(dx & 15) && !(dy & 15) && VL_STDL_TileFits(surf, x, y)
		&& VL_STDL_TileFits(surf, x + (n - 1) * dx, y + (n - 1) * dy))
	{
		int i = 0;
		while (i < n && bg[i] && !fg[i])
			++i;
		if (i == n)
		{
#ifdef CK_STDL_PROFILE
			vl_stdl_blits += n;
#endif
			vl_stdl_tile_run(pixels + (uint32_t)((uint16_t)y * (uint16_t)stride) + (x >> 4) * 8, stride,
				(long)dy * stride + (dx >> 4) * 8, bg, n);
			return;
		}
	}

	for (int i = 0; i < n; ++i, x += dx, y += dy)
	{
		if (!VL_STDL_TileFits(surf, x, y))
		{
			if (bg[i])
				VL_STDL_UnmaskedToSurface((void *)bg[i], dst_surface, x, y, 16, 16);
			if (fg[i])
				VL_STDL_MaskedBlitToSurface((void *)fg[i], dst_surface, x, y, 16, 16);
			continue;
		}
		uint8_t *d = pixels + (uint32_t)((uint16_t)y * (uint16_t)stride) + (x >> 4) * 8;
		if (bg[i])
		{
			VL_STDL_COUNTBLIT();
			vl_stdl_copy16(d, stride, (const uint8_t *)bg[i], 8);
		}
		if (fg[i])
		{
			VL_STDL_COUNTBLIT();
			vl_stdl_masked_rows(d, stride, (const uint16_t *)fg[i], 10, 1, 16);
		}
	}
}

void VL_STDL_ComposeTile(uint8_t *dst, const void *bg, const void *fg)
{
	vl_stdl_copy16(dst, 8, (const uint8_t *)bg, 8);
	vl_stdl_masked_rows(dst, 8, (const uint16_t *)fg, 10, 1, 16);
}

void VL_STDL_Tile16m(void *dst_surface, int x, int y, const void *src)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)dst_surface;
	if (!VL_STDL_TileFits(surf, x, y))
	{
		VL_STDL_MaskedBlitToSurface((void *)src, dst_surface, x, y, 16, 16);
		return;
	}
	VL_STDL_COUNTBLIT();
	VL_STDL_Writable(surf);
	vl_stdl_masked_rows(VL_STDL_TileAt(surf, x, y), surf->stride, (const uint16_t *)src, 10, 1, 16);
}

void VL_STDL_CopyTiles(void *src_surface, void *dst_surface, const uint8_t *tx, const uint8_t *ty, int n)
{
	VL_STDL_Surface *src = (VL_STDL_Surface *)src_surface;
	VL_STDL_Surface *dst = (VL_STDL_Surface *)dst_surface;
	if (n <= 0)
		return;
	STDL_Surface *ss = VL_STDL_Target(src);
	STDL_Surface *ds = VL_STDL_Target(dst);
	// SurfaceToSurface's fast path, for whole tiles: anything else goes
	// through it.
	bool direct = ss->mask == NULL && ds->mask == NULL;
	unsigned maxX = (unsigned)((ss->w < ds->w ? ss->w : ds->w) - 16);
	unsigned maxY = (unsigned)((ss->h < ds->h ? ss->h : ds->h) - 16);
	VL_STDL_Writable(dst);
	const uint8_t *sp = ss->pixels;
	uint8_t *dp = ds->pixels;
	long sStride = ss->stride, dStride = ds->stride;
	// Offsets of tiles to copy, gathered and handed over a batch at a time.
	long off[32];
	int m = 0;
	for (int i = 0; i < n; ++i)
	{
		int x = tx[i] * 16, y = ty[i] * 16;
		if (!direct || (unsigned)x > maxX || (unsigned)y > maxY)
		{
			VL_STDL_SurfaceToSurface(src_surface, dst_surface, x, y, x, y, 16, 16);
			continue;
		}
		VL_STDL_COUNTBLIT();
#ifdef CK_STDL_PROFILE
		// Counted as SurfaceToSurface counts it, so the profile log's
		// counts compare with builds from before this existed.
		vl_stdl_fast++;
#endif
		if (sStride != dStride)
		{
			vl_stdl_copy16(dp + (uint32_t)((uint16_t)y * (uint16_t)dStride) + tx[i] * 8, dStride,
				sp + (uint32_t)((uint16_t)y * (uint16_t)sStride) + tx[i] * 8, sStride);
			continue;
		}
		off[m++] = (long)(uint32_t)((uint16_t)y * (uint16_t)sStride) + tx[i] * 8;
		if (m == 32)
		{
			vl_stdl_copy_tiles(dp, sp, sStride, off, m);
			m = 0;
		}
	}
	vl_stdl_copy_tiles(dp, sp, sStride, off, m);
}

// ===================================================================
// 1bpp sources (fonts, intro pictures, sprite masks)
// ===================================================================

// The 16 bits of a 1bpp row starting at bit offset off (which may be
// negative or run past the end; those bits read as zero). w is the row's
// width in bits, so the bits in the last byte beyond w are ignored.
static uint16_t VL_STDL_Bits16(const uint8_t *row, int w, int off)
{
	int nbytes = (w + 7) >> 3;
	int byte = off >> 3; // floor
	int sh = off & 7;
	uint32_t v = 0;
	for (int i = 0; i < 3; ++i)
	{
		int b = byte + i;
		v <<= 8;
		if (b >= 0 && b < nbytes)
			v |= row[b];
	}
	uint16_t bits = (uint16_t)(v >> (8 - sh));
	// Trim bits past the width.
	int lastOff = w - off; // bits of this word that are inside the source
	if (lastOff < 16)
		bits &= (lastOff <= 0) ? 0 : (uint16_t)(0xFFFF << (16 - lastOff));
	return bits;
}

// Bits of the group that fall inside [x, x + w) on the destination.
static uint16_t VL_STDL_Cover(int j, int x, int w)
{
	int gs = j * 16;
	int a = x - gs, b = x + w - gs; // in group coordinates
	if (a < 0)
		a = 0;
	if (b > 16)
		b = 16;
	if (a >= b)
		return 0;
	return (uint16_t)((0xFFFF >> a) & (0xFFFF << (16 - b)));
}

typedef enum
{
	VL_STDL_Bit_Set,  // pixel = bit ? colour : 0, planes in mapmask
	VL_STDL_Bit_Xor,  // planes with a colour bit ^= pattern
	VL_STDL_Bit_Blit, // pixel = colour where bit set
} VL_STDL_BitOp;

static void VL_STDL_BitOpToSurface(void *src, void *dst_surface, int x, int y, int w, int h, int colour, int mapmask, VL_STDL_BitOp op)
{
	VL_STDL_COUNTBLIT();
	VL_STDL_Surface *surf = (VL_STDL_Surface *)dst_surface;
	STDL_Surface *s = VL_STDL_Target(surf);
	VL_STDL_Writable(surf);
	int pitch = (w + 7) >> 3;
	int j0 = x >> 4, j1 = (x + w - 1) >> 4;
	if (j0 < 0)
		j0 = 0;
	if (j1 >= surf->groups)
		j1 = surf->groups - 1;
	if (w <= 0 || j0 > j1)
		return;
	mapmask &= 0xF;

	for (int _y = 0; _y < h; ++_y)
	{
		int yy = y + _y;
		if (yy < 0 || yy >= surf->h)
			continue;
		const uint8_t *row = (const uint8_t *)src + _y * pitch;
		uint16_t *d = (uint16_t *)(s->pixels + yy * surf->stride + j0 * 8);
		for (int j = j0; j <= j1; ++j, d += 4)
		{
			uint16_t cover = VL_STDL_Cover(j, x, w);
			uint16_t pat = (uint16_t)(VL_STDL_Bits16(row, w, j * 16 - x) & cover);
			for (int p = 0; p < 4; ++p)
			{
				bool cbit = (colour >> p) & 1;
				switch (op)
				{
				case VL_STDL_Bit_Set:
					if (mapmask & (1 << p))
						d[p] = (uint16_t)((d[p] & ~cover) | (cbit ? pat : 0));
					break;
				case VL_STDL_Bit_Xor:
					if (cbit)
						d[p] ^= pat;
					break;
				case VL_STDL_Bit_Blit:
					if (cbit)
						d[p] |= pat;
					else
						d[p] &= (uint16_t)~pat;
					break;
				}
			}
		}
	}
}

static void VL_STDL_BitToSurface(void *src, void *dst_surface, int x, int y, int w, int h, int colour)
{
	// No count here: VL_STDL_BitOpToSurface counts on our behalf.
	VL_STDL_BitOpToSurface(src, dst_surface, x, y, w, h, colour, 0xF, VL_STDL_Bit_Set);
}

static void VL_STDL_BitToSurface_PM(void *src, void *dst_surface, int x, int y, int w, int h, int colour, int mapmask)
{
	// No count here: VL_STDL_BitOpToSurface counts on our behalf.
	VL_STDL_BitOpToSurface(src, dst_surface, x, y, w, h, colour, mapmask, VL_STDL_Bit_Set);
}

static void VL_STDL_BitXorWithSurface(void *src, void *dst_surface, int x, int y, int w, int h, int colour)
{
	VL_STDL_BitOpToSurface(src, dst_surface, x, y, w, h, colour, 0xF, VL_STDL_Bit_Xor);
}

static void VL_STDL_BitBlitToSurface(void *src, void *dst_surface, int x, int y, int w, int h, int colour)
{
	VL_STDL_BitOpToSurface(src, dst_surface, x, y, w, h, colour, 0xF, VL_STDL_Bit_Blit);
}

// Draws a sprite's silhouette: the source is a converted masked sprite
// (VH_DrawSpriteMask and VH_DrawShiftedSpriteMask are its only callers)
// and every opaque pixel becomes colour.
static void VL_STDL_BitInvBlitToSurface(void *src, void *dst_surface, int x, int y, int w, int h, int colour)
{
	VL_STDL_COUNTBLIT();
	VL_STDL_Surface *surf = (VL_STDL_Surface *)dst_surface;
	STDL_Surface *s = VL_STDL_Target(surf);
	VL_STDL_Writable(surf);
	x &= ~7;
	int ng = ((w >> 3) + 1) >> 1;
	int gx = x >> 4;
	int phase8 = x & 8;
	int rowWords = ng * 5;
	const uint16_t *sp = (const uint16_t *)src;

	int jEnd = gx + ng + (phase8 ? 1 : 0);
	int j0 = gx < 0 ? 0 : gx;
	int j1 = jEnd > surf->groups ? surf->groups : jEnd;
	if (j0 >= j1)
		return;

	for (int _y = 0; _y < h; ++_y, sp += rowWords)
	{
		int yy = y + _y;
		if (yy < 0 || yy >= surf->h)
			continue;
		uint16_t *d = (uint16_t *)(s->pixels + yy * surf->stride + j0 * 8);
		for (int j = j0; j < j1; ++j, d += 4)
		{
			int k = j - gx;
			uint16_t m;
			if (!phase8)
				m = sp[k * 5];
			else
			{
				uint16_t prev = (k > 0) ? sp[(k - 1) * 5] : 0xFFFF;
				uint16_t cur = (k < ng) ? sp[k * 5] : 0xFFFF;
				m = (uint16_t)((prev << 8) | (cur >> 8));
			}
			uint16_t pat = (uint16_t)~m;
			if (!pat)
				continue;
			for (int p = 0; p < 4; ++p)
			{
				if (colour & (1 << p))
					d[p] |= pat;
				else
					d[p] &= m;
			}
		}
	}
}

// ===================================================================
// The Terminator intro and the fizzle fade (contracts in id_vl_stdl.h)
// ===================================================================

// id_vl_stdl_s.S: row pairs of one plane, as runs of words.
typedef struct
{
	const void *entry;
	long offset;
} VL_STDL_Seg;
#define VL_STDL_RUN 22
extern const void *vl_stdl_plane_zero[VL_STDL_RUN + 1];
extern const void *vl_stdl_plane_words[VL_STDL_RUN + 1];
extern const void *vl_stdl_plane_bytes[VL_STDL_RUN + 1];
extern void vl_stdl_plane_lo(void);
extern void vl_stdl_plane_hi(void);
extern void vl_stdl_plane_rows(uint8_t *dst, long stride, const uint8_t *src, long srcStride,
	long pairs, const VL_STDL_Seg *segs, long nsegs);

// Adds the segments for n words from word j on, from one of the run
// tables (split into runs of at most VL_STDL_RUN).
static int VL_STDL_AddRun(VL_STDL_Seg *seg, int ns, const void **table, int j, int n)
{
	while (n > 0)
	{
		int k = n < VL_STDL_RUN ? n : VL_STDL_RUN;
		seg[ns].entry = table[k];
		seg[ns].offset = 8L * (j + k - VL_STDL_RUN);
		ns++;
		j += k;
		n -= k;
	}
	return ns;
}

void VL_STDL_TermCommander(int xb, int lb, const uint8_t *src, int nb, int rb, int srcStride)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)vl_emuegavgaadapter.screen;
	STDL_Surface *s = VL_STDL_Target(surf);
	VL_STDL_Writable(surf);

	// Clip the row to the surface (the intro never needs it).
	int cols = surf->groups * 2;
	if (xb < 0 || xb >= cols || lb < 0 || nb < 0 || rb < 0)
		return;
	if (xb + lb > cols)
		lb = cols - xb;
	if (xb + lb + nb > cols)
		nb = cols - xb - lb;
	if (xb + lb + nb + rb > cols)
		rb = cols - xb - lb - nb;

	// Words from the one holding column xb. A row runs a byte further
	// either side when it starts or ends mid-word; those columns are
	// off the screen (the row is 336 pixels, the screen 320 starting
	// within its first byte), so they are written as zeros.
	int c0 = xb & ~1;
	int s0 = xb + lb, s1 = s0 + nb;  // source columns
	int cEnd = (s1 + rb + 1) & ~1;
	if (cEnd > cols)
		cEnd = cols & ~1;
	VL_STDL_Seg seg[16];
	int ns = 0, j = 0, consumed = 0;

	ns = VL_STDL_AddRun(seg, ns, vl_stdl_plane_zero, j, (s0 - c0) >> 1);
	j = (s0 - c0) >> 1;
	if (nb > 0)
	{
		int cc = s0;
		if (cc & 1)
		{
			seg[ns].entry = (const void *)vl_stdl_plane_lo;
			seg[ns].offset = 8L * j++;
			ns++;
			cc++;
			consumed = 1;
		}
		int m = (s1 - cc) >> 1;
		bool aligned = !(((uintptr_t)src + consumed) & 1) && !(srcStride & 1);
		ns = VL_STDL_AddRun(seg, ns, aligned ? vl_stdl_plane_words : vl_stdl_plane_bytes, j, m);
		j += m;
		cc += 2 * m;
		if (cc < s1)
		{
			seg[ns].entry = (const void *)vl_stdl_plane_hi;
			seg[ns].offset = 8L * j++;
			ns++;
		}
	}
	int words = (cEnd - c0) >> 1;
	if (words > j)
		ns = VL_STDL_AddRun(seg, ns, vl_stdl_plane_zero, j, words - j);

	int rows = surf->h < 200 ? surf->h : 200;
	vl_stdl_plane_rows(s->pixels + (c0 >> 1) * 8 + 2, surf->stride, src, srcStride, rows >> 1, seg, ns);
}

static struct
{
	void *surf;
	// The picture as padded word rows (see VL_STDL_TermCredit).
	const uint8_t *src;
	int bw, h;
	uint16_t *words;
	// Per page: the rows [y0, y1) and groups [g0, g1) last drawn.
	int y0[2], y1[2], g0[2], g1[2];
} vl_stdl_credit;

// Zeroes planes 2 and 3 over groups [g0, g1) of rows [y0, y1).
static void VL_STDL_ClearPlanes23(VL_STDL_Surface *surf, STDL_Surface *s, int y0, int y1, int g0, int g1)
{
	if (g0 < 0)
		g0 = 0;
	if (g1 > surf->groups)
		g1 = surf->groups;
	if (y0 < 0)
		y0 = 0;
	if (y1 > surf->h)
		y1 = surf->h;
	for (int y = y0; y < y1; ++y)
	{
		uint32_t *d = (uint32_t *)(s->pixels + (uint32_t)((uint16_t)y * (uint16_t)surf->stride) + g0 * 8 + 4);
		for (int g = g0; g < g1; ++g, d += 2)
			*d = 0;
	}
}

void VL_STDL_TermCredit(const uint8_t *a, const uint8_t *b, int bw, int h, int x, int y)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)vl_emuegavgaadapter.screen;
	STDL_Surface *s = VL_STDL_Target(surf);
	int page = surf->pages > 1 ? surf->activePage : 0;
	VL_STDL_Writable(surf);

	if (vl_stdl_credit.surf != surf)
	{
		// A new screen surface starts cleared: nothing to erase.
		free(vl_stdl_credit.words);
		memset(&vl_stdl_credit, 0, sizeof(vl_stdl_credit));
		vl_stdl_credit.surf = surf;
	}

	int nw = (bw + 1) >> 1; // source words a row
	int sh = x & 15;
	int g0 = x >> 4, g1 = g0 + nw + 1;
	int y0 = y, y1 = y + h;
	int rows = surf->h < 200 ? surf->h : 200;
	if (y0 < 0)
		y0 = 0;
	if (y1 > rows)
		y1 = rows;
	if (y1 < y0)
		y1 = y0;

	// Erase what the page showed and this frame does not overwrite.
	{
		int oy0 = vl_stdl_credit.y0[page], oy1 = vl_stdl_credit.y1[page];
		int og0 = vl_stdl_credit.g0[page], og1 = vl_stdl_credit.g1[page];
		if (oy1 > oy0)
		{
			// Old rows above and below the new ones, whole width.
			VL_STDL_ClearPlanes23(surf, s, oy0, oy1 < y0 ? oy1 : y0, og0, og1);
			VL_STDL_ClearPlanes23(surf, s, oy0 > y1 ? oy0 : y1, oy1, og0, og1);
			// Shared rows: the old groups either side of the new ones.
			int sy0 = oy0 > y0 ? oy0 : y0, sy1 = oy1 < y1 ? oy1 : y1;
			if (sy1 > sy0)
			{
				VL_STDL_ClearPlanes23(surf, s, sy0, sy1, og0, og1 < g0 ? og1 : g0);
				VL_STDL_ClearPlanes23(surf, s, sy0, sy1, og0 > g1 ? og0 : g1, og1);
			}
		}
		vl_stdl_credit.y0[page] = y0;
		vl_stdl_credit.y1[page] = y1;
		vl_stdl_credit.g0[page] = g0;
		vl_stdl_credit.g1[page] = g1;
	}

	// The picture as rows of words with a zero word either side, so
	// that the long at word j is (word j - 1, word j) and a group is one
	// read and one shift a plane. Rebuilt when the credit changes.
	int pitch = nw + 2;
	if (vl_stdl_credit.src != a || vl_stdl_credit.bw != bw || vl_stdl_credit.h != h)
	{
		free(vl_stdl_credit.words);
		vl_stdl_credit.words = (uint16_t *)calloc((size_t)pitch * h * 2, sizeof(uint16_t));
		vl_stdl_credit.src = a;
		vl_stdl_credit.bw = bw;
		vl_stdl_credit.h = h;
		if (!vl_stdl_credit.words)
			return;
		for (int r = 0; r < h; ++r)
		{
			uint16_t *wa = vl_stdl_credit.words + (size_t)r * pitch * 2;
			uint16_t *wb = wa + pitch;
			for (int k = 0; k < bw; ++k)
			{
				int sh8 = (k & 1) ? 0 : 8;
				wa[1 + (k >> 1)] |= (uint16_t)(a[r * bw + k] << sh8);
				wb[1 + (k >> 1)] |= (uint16_t)(b[r * bw + k] << sh8);
			}
		}
	}
	if (!vl_stdl_credit.words)
		return;

	// Groups of the new picture that are on the surface.
	int j0 = g0 < 0 ? -g0 : 0;
	int j1 = nw + 1;
	if (g0 + j1 > surf->groups)
		j1 = surf->groups - g0;
	for (int yy = y0; yy < y1; ++yy)
	{
		const uint16_t *pa = vl_stdl_credit.words + (size_t)(yy - y) * pitch * 2 + j0;
		const uint16_t *pb = pa + pitch;
		uint16_t *d = (uint16_t *)(s->pixels + (uint32_t)((uint16_t)yy * (uint16_t)surf->stride) + (g0 + j0) * 8 + 4);
		for (int j = j0; j < j1; ++j, d += 4)
		{
			d[0] = (uint16_t)(*(const uint32_t *)pa++ >> sh);
			d[1] = (uint16_t)(*(const uint32_t *)pb++ >> sh);
		}
	}
}

void VL_STDL_FizzleStep(void *src_surface, int y0, int y1, const uint16_t *xs)
{
	// Two pixels a row, from the rows' first: a call a pixel, with its
	// clip and two multiplies, cost 1,400 cycles each and made the fade
	// 14 seconds. The source is read once for both pages, as longs under
	// the pixel's bit in both words.
	static const uint32_t bits[16] = {
		0x80008000, 0x40004000, 0x20002000, 0x10001000,
		0x08000800, 0x04000400, 0x02000200, 0x01000100,
		0x00800080, 0x00400040, 0x00200020, 0x00100010,
		0x00080008, 0x00040004, 0x00020002, 0x00010001,
	};
	VL_STDL_Surface *src = (VL_STDL_Surface *)src_surface;
	VL_STDL_Surface *surf = (VL_STDL_Surface *)vl_emuegavgaadapter.screen;
	int w = src->w < surf->w ? src->w : surf->w;
	int h = src->h < surf->h ? src->h : surf->h;
	if (y0 < 0 || y1 >= h || y0 > y1)
		return;
	VL_STDL_Writable(surf);
	int sstride = src->stride, dstride = surf->stride;
	const uint8_t *sr = VL_STDL_Target(src)->pixels + (uint32_t)((uint16_t)y0 * (uint16_t)sstride);
	uint32_t off0 = (uint32_t)((uint16_t)y0 * (uint16_t)dstride);
	uint8_t *d0 = surf->page[0]->pixels + off0;
	uint8_t *d1 = surf->pages > 1 ? surf->page[1]->pixels + off0 : NULL;
	for (int y = y0; y <= y1; ++y, sr += sstride, d0 += dstride)
	{
		for (int k = 0; k < 2; ++k)
		{
			unsigned x = *xs++;
			if (x >= (unsigned)w)
				continue;
			unsigned off = (x >> 4) << 3;
			uint32_t bb = bits[x & 15], nb = ~bb;
			const uint32_t *sl = (const uint32_t *)(sr + off);
			uint32_t s0 = sl[0] & bb, s1 = sl[1] & bb;
			uint32_t *p = (uint32_t *)(d0 + off);
			p[0] = (p[0] & nb) | s0;
			p[1] = (p[1] & nb) | s1;
			if (d1)
			{
				p = (uint32_t *)(d1 + off);
				p[0] = (p[0] & nb) | s0;
				p[1] = (p[1] & nb) | s1;
			}
		}
		if (d1)
			d1 += dstride;
	}
}

void VL_STDL_FizzleShow(bool always)
{
	// With two pages, VL_STDL_FizzlePixel has put each pixel on the one
	// shown already; a present a step would only add a wait for its flip
	// to the next step's first pixel, two VBLs a step. A copied screen
	// shows nothing until it is presented, so at most once a VBL.
	static uint32_t last;
	uint32_t now = *(volatile uint32_t *)0x466;
	if (always || (vl_stdl_copyPresent && now != last))
	{
		last = now;
		VL_Present();
	}
}

void VL_STDL_PaceVBLs(int n)
{
	// _frclock: TOS's VBL count (we run in supervisor mode).
	static uint32_t last;
	volatile uint32_t *frclock = (volatile uint32_t *)0x466;
	uint32_t now = *frclock;
	// After a stall (a load, a menu), start again from here rather than
	// presenting the next few frames as fast as possible to catch up.
	if (now - last > (uint32_t)n * 4)
		last = now - n;
	while ((now = *frclock) - last < (uint32_t)n)
		STDL_WaitVBL();
	last = now;
}

// The game's frame pacing (contract in id_vl_stdl.h).
// Automatic pacing goes no slower than 4 VBLs a frame (12.5 a second
// at 50Hz): a frame that needs more is shown late instead. It stopped at
// 3 while a single late frame set the pace; decided over a window, a
// level whose frames mostly need 4 (the busier ones do on an 8MHz STE,
// and most do on an ST without hardware scrolling) is steadier there
// than at 3 with every sixth frame late. A fixed pace can be set up to
// VL_STDL_PACE_FIXED_MAX.
#define VL_STDL_PACE_MAX 4
// A demo moves by the same three tics every frame however long the frame
// was shown, so a slower pace is a slower game there, not a coarser one:
// at 4 VBLs it plays at 54% of its speed, against 71% at 3. So from
// VL_STDL_PACE_DEMO_SLOW VBLs a demo's pace slows only once
// VL_STDL_PACE_DEMO_LATE frames of a window are late: an 8MHz STE's
// demos, with a frame in ten late at 3 VBLs, stay there, and a plain
// ST's, with four in ten, go to a steady 4. Nor is a demo paced faster
// than its tics take, less 8%: it waits for them anyway (RFL_CalcTics),
// and three tics are 42.9ms, a little over the two VBLs that a Mega
// STE's frames fit, so that wait made every frame a third VBL late. At a
// pace that covers its tics the pacer is the demo's wait
// (VL_STDL_PaceCoversDemo): two VBLs at 50Hz, the demo 7% fast.
#define VL_STDL_PACE_DEMO_SLOW 3
#define VL_STDL_PACE_DEMO_LATE 12
#define VL_STDL_PACE_FIXED_MAX 6
// Automatic pacing decides from windows of this many frames (two seconds
// at 3 VBLs), not from a frame: a pace that follows single frames
// alternates between two wherever the work is near a whole number of
// VBLs, and the change of pace is seen far more than the odd late frame.
#define VL_STDL_PACE_WINDOW 32
// Late frames that slow the pace, at once: this many within a window, or
// VL_STDL_PACE_LATE in it and in the window before. One window with four
// was the rule at first. A level that an 8MHz STE draws at 2 VBLs with
// one frame in 45 late has such a window every half minute, a busy
// moment that is over by the next: the pace changed there about four
// times a minute of play, and once or twice with this.
#define VL_STDL_PACE_LATE_NOW 8
#define VL_STDL_PACE_LATE 4
// Speeding up takes a window in which every frame but one would have
// fitted the faster pace. Each time the faster pace then fails within
// VL_STDL_PACE_SETTLE windows (20 seconds at 2 VBLs), twice as many such
// windows are asked for before the next try, up to this many (30 seconds
// at 3 VBLs): a level whose frames nearly fit is then left at the slower
// pace. Which pace such a level gets depends on where in it the player
// is: two runs of one level on an 8MHz STE spent 87% and 29% of their
// frames at 2 VBLs, the rest at 3, which is more than these numbers
// moved it when others were tried.
#define VL_STDL_PACE_HOLD_MAX 16
#define VL_STDL_PACE_SETTLE 16
#ifdef CK_STDL_PROFILE
// A profile build takes these from OMNISPK.CFG, to try others.
static int vl_stdl_paceLateCfg = VL_STDL_PACE_LATE, vl_stdl_paceHoldMaxCfg = VL_STDL_PACE_HOLD_MAX, vl_stdl_paceSettleCfg = VL_STDL_PACE_SETTLE;
static int vl_stdl_paceLateNowCfg = VL_STDL_PACE_LATE_NOW;
#undef VL_STDL_PACE_LATE_NOW
#define VL_STDL_PACE_LATE_NOW vl_stdl_paceLateNowCfg
#undef VL_STDL_PACE_LATE
#undef VL_STDL_PACE_HOLD_MAX
#undef VL_STDL_PACE_SETTLE
#define VL_STDL_PACE_LATE vl_stdl_paceLateCfg
#define VL_STDL_PACE_HOLD_MAX vl_stdl_paceHoldMaxCfg
#define VL_STDL_PACE_SETTLE vl_stdl_paceSettleCfg
#endif
static int vl_stdl_paceCfg = -1;  // vl_frameVBLs: 0 automatic, n a fixed n (unset: 3 on an ST, STE or Mega STE, else 2)
static int vl_stdl_paceEven = 1;  // vl_evenTics
static int vl_stdl_paceN = 2;     // automatic: VBLs a frame is shown for now
static int vl_stdl_paceFrames;    // automatic: frames of this window so far,
static int vl_stdl_paceLate;      // those shown late,
static int vl_stdl_paceLateBefore; // the late frames of the window before, at this pace
static int vl_stdl_paceEarly;     // and those that would have fitted a faster pace
static int vl_stdl_paceHold = 1;  // clean windows wanted before speeding up
static int vl_stdl_paceClean;     // clean windows in a row
static int vl_stdl_paceSince = 1000; // windows since the pace last sped up
static int vl_stdl_paceTics;      // the game tics a frame at this pace moves by, 0 for the clock's
static uint8_t vl_stdl_paceEvenTics[VL_STDL_PACE_FIXED_MAX + 1]; // the even step at each pace, 0 for none
static uint8_t vl_stdl_paceCoverTics[VL_STDL_PACE_FIXED_MAX + 1]; // the most tics each pace's time is within 8% of
static bool vl_stdl_paceCovers;   // the last frame was held for its demo's tics
static uint32_t vl_stdl_paceLast; // _frclock at the last frame's present

#ifdef CK_STDL_PROFILE
// A profile build writes its figures to the log every 64 frames, which
// takes 130-290ms on an 8MHz machine. Counted as the game's, those frames
// were late ones or stalls twice in every other window, so automatic
// pacing never saw the clean windows it speeds up on and a profile build
// did not pace as a release build does.
bool vl_stdl_paceLogged;
#endif

int VL_STDL_PaceTics(void)
{
	return vl_stdl_paceTics;
}

bool VL_STDL_PaceCoversDemo(void)
{
	return vl_stdl_paceCovers;
}

void VL_STDL_PaceFrame(int minTics, bool demo)
{
	volatile uint32_t *frclock = (volatile uint32_t *)0x466;
	if (vl_stdl_paceCfg < 0)
	{
		// Unset, a fixed pace: 3 VBLs on an ST, an STE or a Mega STE,
		// which an 8MHz STE holds for every frame of a level where
		// automatic pacing changed between 2 and 3 once or twice a
		// minute, and 2 on a TT or a Falcon, which have the time.
		const STDL_MachineInfo *mi = STDL_GetMachineInfo();
		int unset = (mi && mi->mch_cookie >= 0x00020000UL) ? 2 : 3;
		vl_stdl_paceCfg = CFG_GetConfigInt("vl_frameVBLs", unset);
		if (vl_stdl_paceCfg < 0 || vl_stdl_paceCfg > VL_STDL_PACE_FIXED_MAX)
			vl_stdl_paceCfg = unset;
		vl_stdl_paceEven = CFG_GetConfigInt("vl_evenTics", 1);
#ifdef CK_STDL_PROFILE
		vl_stdl_paceLateCfg = CFG_GetConfigInt("vl_paceLate", vl_stdl_paceLateCfg);
		vl_stdl_paceLateNowCfg = CFG_GetConfigInt("vl_paceLateNow", vl_stdl_paceLateNowCfg);
		vl_stdl_paceHoldMaxCfg = CFG_GetConfigInt("vl_paceHoldMax", vl_stdl_paceHoldMaxCfg);
		vl_stdl_paceSettleCfg = CFG_GetConfigInt("vl_paceSettle", vl_stdl_paceSettleCfg);
#endif
		// The even step at each pace: the whole number of the game's
		// 70Hz tics nearest to the time n VBLs take, where that is
		// within 8% of it. At 50Hz that is 3, 4, 6, 7 and 8 tics for 2
		// to 6 VBLs (2.8, 4.2, 5.6, 7 and 8.4), and none for one VBL's
		// 1.4; at 60Hz 5, 6 and 7 for 4 to 6 VBLs (4.67, 5.83, 7) and
		// none below, where the nearest step is a seventh out.
		int hz = STDL_SetRefresh(-1);
		if (hz < 40 || hz > 80)
			hz = 50;
		for (int i = 1; i <= VL_STDL_PACE_FIXED_MAX; i++)
		{
			int exact = i * 70; // the VBLs' time in tics, times hz
			int tics = (exact + hz / 2) / hz;
			int off = tics * hz - exact;
			if (off < 0)
				off = -off;
			vl_stdl_paceEvenTics[i] = (vl_stdl_paceEven && off * 100 <= exact * 8) ? tics : 0;
			vl_stdl_paceCoverTics[i] = (exact * 100) / (hz * 92);
		}
		CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "VL_STDL: frames paced %s%d VBLs at %dHz, %s steps\n",
			vl_stdl_paceCfg ? "to " : "automatically, up to ", vl_stdl_paceCfg ? vl_stdl_paceCfg : VL_STDL_PACE_MAX,
			hz, vl_stdl_paceEven ? "even" : "the clock's");
	}
	uint32_t now = *frclock;
	// VBLs since the last present: what this frame would be shown after
	// with no pacing (the flip comes at the VBL after the present).
	uint32_t took = now - vl_stdl_paceLast;
#ifdef CK_STDL_PROFILE
	if (vl_stdl_paceLogged)
	{
		vl_stdl_paceLogged = false;
		if (took > (uint32_t)(vl_stdl_paceCfg ? vl_stdl_paceCfg : vl_stdl_paceN))
		{
			vl_stdl_paceLast = now;
			return;
		}
	}
#endif
	// After a stall (a load, a menu) start again from here.
	if (took > 2 * VL_STDL_PACE_FIXED_MAX)
	{
		vl_stdl_paceLast = now;
		vl_stdl_paceFrames = vl_stdl_paceLate = vl_stdl_paceEarly = 0;
		vl_stdl_paceLateBefore = 0;
		vl_stdl_paceTics = 0;
		vl_stdl_paceCovers = false;
		return;
	}
	int n = vl_stdl_paceCfg;
	if (!n)
	{
		// No faster than the tics the game waits for whatever the pace:
		// one VBL is less than the two a frame of play takes, so that
		// pace was only ever tried and given up.
		int min = 1, max = VL_STDL_PACE_MAX;
		while (min < VL_STDL_PACE_MAX && vl_stdl_paceCoverTics[min] < minTics)
			min++;
		n = vl_stdl_paceN;
		if (n < min)
			n = min;
		int lateNow = VL_STDL_PACE_LATE_NOW, lateTwice = VL_STDL_PACE_LATE;
		if (demo && n >= VL_STDL_PACE_DEMO_SLOW)
			lateNow = lateTwice = VL_STDL_PACE_DEMO_LATE;
		vl_stdl_paceFrames++;
		if (took > (uint32_t)n)
			vl_stdl_paceLate++;
		else if (took < (uint32_t)n)
			vl_stdl_paceEarly++;
		bool restart = false;
		if (n < max && (vl_stdl_paceLate >= lateNow
			|| (vl_stdl_paceLate >= lateTwice && vl_stdl_paceLateBefore >= lateTwice)))
		{
			// Too slow for this pace. If it had only just sped up, be
			// slower to believe the next quiet spell.
			n++;
			if (vl_stdl_paceSince < VL_STDL_PACE_SETTLE)
			{
				if (vl_stdl_paceHold < VL_STDL_PACE_HOLD_MAX)
					vl_stdl_paceHold *= 2;
			}
			else
				vl_stdl_paceHold = 1;
			vl_stdl_paceSince = VL_STDL_PACE_SETTLE;
			vl_stdl_paceClean = 0;
			vl_stdl_paceLate = 0;
			restart = true;
		}
		else if (vl_stdl_paceFrames >= VL_STDL_PACE_WINDOW)
		{
			if (vl_stdl_paceSince < VL_STDL_PACE_SETTLE)
				vl_stdl_paceSince++;
			if (n > min && !vl_stdl_paceLate && vl_stdl_paceEarly >= VL_STDL_PACE_WINDOW - 1)
			{
				if (++vl_stdl_paceClean >= vl_stdl_paceHold)
				{
					n--;
					vl_stdl_paceClean = 0;
					vl_stdl_paceSince = 0;
					vl_stdl_paceLate = 0;
				}
			}
			else
				vl_stdl_paceClean = 0;
			restart = true;
		}
		if (restart)
		{
			// A window's late frames count towards the next one's
			// only at the same pace.
			vl_stdl_paceLateBefore = vl_stdl_paceLate;
			vl_stdl_paceFrames = vl_stdl_paceLate = vl_stdl_paceEarly = 0;
		}
		vl_stdl_paceN = n;
	}
	// The step, the same for every frame at this pace. The clock's own
	// count comes out as 3,3,3,3,2 at 2 VBLs of a 50Hz display and
	// 4,4,4,4,5 at 3, a scroll that jolts every fifth frame; the even
	// step runs the game 7% fast at 2 VBLs and 5% slow at 3 in exchange.
	vl_stdl_paceTics = vl_stdl_paceEvenTics[n];
	vl_stdl_paceCovers = demo && vl_stdl_paceCoverTics[n] >= minTics;
#ifdef CK_STDL_PROFILE
	uint32_t t0 = STDL_GetHz38400();
#endif
	while ((now = *frclock) - vl_stdl_paceLast < (uint32_t)n)
		STDL_WaitVBL();
#ifdef CK_STDL_PROFILE
	vl_stdl_paceWaitAcc += STDL_GetHz38400() - t0;
#endif
	vl_stdl_paceLast = now;
}

bool VL_STDL_SmoothScroll(void)
{
	return !vl_stdl_copyPresent || vl_stdl_copyStep == 1;
}

// ===================================================================
// Scrolling and presenting
// ===================================================================

void SD_STDL_RequeueVBL(void); // id_sd_stdl.c

// Copies a page that has left its travel back to the far end of it.
static void VL_STDL_CopyBack(VL_STDL_Surface *surf, int p)
{
	uint8_t *from = surf->page[p]->pixels;
	uint8_t *lo = surf->lo[p];
	uint8_t *hi = lo + 2 * VL_STDL_SLACK;
	size_t pageBytes = (size_t)surf->stride * surf->h;
	uint8_t *target = (from < lo) ? hi : lo;
#ifdef CK_STDL_PROFILE
	vl_stdl_movesAcc++;
	if (surf->pages == 2 && (VL_STDL_OnScreen(from, pageBytes) || VL_STDL_OnScreen(target, pageBytes)))
		vl_stdl_movedShown++;
#endif
	VL_STDL_MovePage(target, from, pageBytes);
	surf->page[p]->pixels = target;
}

void VL_STDL_BeginDraw(void)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)vl_emuegavgaadapter.screen;
	if (!surf || surf->use != VL_SurfaceUsage_FrontBuffer)
		return;
	int p = surf->pages == 2 ? surf->activePage : 0;
	if (surf->place[p])
	{
		// Every tile of it is redrawn this frame (RF_Reposition marked
		// them), so nothing has to come along.
		surf->place[p] = false;
		if (surf->placeAt >= 0 && surf->placeAt <= 2 * VL_STDL_SLACK)
		{
			if (surf->pages == 2)
				VL_STDL_Writable(surf);
			surf->page[p]->pixels = surf->lo[p] + surf->placeAt;
			return;
		}
	}
	uint8_t *at = surf->page[p]->pixels;
	if (at >= surf->lo[p] && at <= surf->lo[p] + 2 * VL_STDL_SLACK)
		return;
	// The page drawn on is off the screen once the last flip has landed.
	VL_STDL_Writable(surf);
	VL_STDL_CopyBack(surf, p);
}

void VL_STDL_PlaceForScroll(void *surface, int tilesAbove, int tilesBelow, int tilesLeft, int tilesRight)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)surface;
	if (!surf || !(surf->canDrift || (surf->use == VL_SurfaceUsage_FrontBuffer && surf->lo[0])))
		return;
	if (tilesAbove < 0)
		tilesAbove = 0;
	if (tilesBelow < 0)
		tilesBelow = 0;
	if (tilesLeft < 0)
		tilesLeft = 0;
	if (tilesRight < 0)
		tilesRight = 0;
	// Bytes the origin can still travel down and up through memory.
	uint32_t up = (uint32_t)tilesAbove * 16 * (uint32_t)surf->stride + (uint32_t)tilesLeft * 8;
	uint32_t down = (uint32_t)tilesBelow * 16 * (uint32_t)surf->stride + (uint32_t)tilesRight * 8;
	uint32_t range = (uint32_t)(2 * VL_STDL_SLACK - 2 * surf->inset);
	uint32_t at;
	if (up + down <= range)
		at = up + (range - up - down) / 2;
	else
		// Not all of it fits: in proportion (in sixteenths of a byte's
		// worth, to stay inside 32 bits without a long division).
		at = (((range >> 4) * (up >> 4)) / ((up + down) >> 4)) << 4;
	at &= ~(uint32_t)7;
	if (surf->use == VL_SurfaceUsage_FrontBuffer)
	{
		surf->placeAt = (long)at;
		surf->place[0] = surf->place[1] = true;
	}
	else
		surf->page[0]->pixels = surf->lo[0] + surf->inset + at;
}

static void VL_STDL_ScrollSurface(void *surface, int x, int y)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)surface;

	if (surf->use == VL_SurfaceUsage_FrontBuffer)
	{
		// Move the logical origin of every page by moving its base
		// pointer, copying a page back to the other end of its block
		// when the pointer would leave it.
		// A page that has left its travel is copied back by
		// VL_STDL_BeginDraw, when it is the page drawn on: the page on
		// show cannot be, as the Shifter would fetch the copy half made.
		// Past the margin there is no memory, so there it is copied
		// whatever it shows (two scrolls without a frame drawn between:
		// not something the refresh manager does).
		ptrdiff_t shift = (ptrdiff_t)(x >> 4) * 8 + (ptrdiff_t)y * surf->stride;
		// A page still to be placed has scrolled from there as well.
		surf->placeAt += shift;
		for (int p = 0; p < surf->pages; ++p)
		{
			surf->page[p]->pixels += shift;
			uint8_t *hi = surf->lo[p] + 2 * VL_STDL_SLACK;
			if (surf->page[p]->pixels < surf->lo[p] - VL_STDL_MARGIN || surf->page[p]->pixels > hi + VL_STDL_MARGIN)
			{
				VL_STDL_Writable(surf);
				VL_STDL_CopyBack(surf, p);
			}
		}
	}
	else
	{
		// Moving a surface doesn't preserve the new bits (id_vl_dos.c).
		STDL_Surface *s = surf->page[0];
		int dest_x = (x < 0) ? -x : 0;
		int dest_y = (y < 0) ? -y : 0;
		int src_x = (x > 0) ? x : 0;
		int src_y = (y > 0) ? y : 0;
		int wOffset = (x) ? -16 : 0;
		int hOffset = (y) ? -16 : 0;
		ptrdiff_t srcOffset = (src_x >> 4) * 8 + (ptrdiff_t)src_y * surf->stride;
		ptrdiff_t destOffset = (dest_x >> 4) * 8 + (ptrdiff_t)dest_y * surf->stride;
		size_t size = (size_t)surf->stride * (surf->h + hOffset) + ((surf->w + wOffset) >> 4) * 8 - surf->stride;
		memmove(s->pixels + destOffset, s->pixels + srcOffset, size);
	}
}

// Present without scroll registers: copy the window into STDL's back
// page and flip. The copy rewrites the whole screen, so nothing on it
// needs restoring, and the page drawn is never on screen.
static void VL_STDL_CopyPresent(VL_STDL_Surface *surf, int scrlX, int scrlY)
{
	int x = scrlX;
	if (vl_stdl_copyStep > 1)
	{
		// To the nearest group, so the picture sits within 8 pixels of
		// where the game put it rather than up to 15 to one side. The
		// page is a group wider than the screen, so both neighbours are
		// inside it.
		x = (x + 8) & ~15;
		if (x + 320 > surf->w)
			x -= 16;
		if (x < 0)
			x = 0;
	}
	STDL_Rect src;
	src.x = (int16_t)x;
	src.y = (int16_t)scrlY;
	src.w = 320;
	src.h = 200;
	STDL_BlitSurface(surf->page[0], &src, STDL_GetVideoSurface(), NULL);
	STDL_Flip();
}

static void VL_STDL_Present(void *surface, int scrlX, int scrlY, bool singleBuffered)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)surface;
	if (surf->use != VL_SurfaceUsage_FrontBuffer)
		return;

	if (!singleBuffered && surf->pages == 2)
		surf->activePage ^= 1;

#ifdef CK_STDL_PROFILE
	if (vl_stdl_nFrames < VL_STDL_FRAMES)
	{
		VL_STDL_FrameRec *r = &vl_stdl_frames[vl_stdl_nFrames++];
		r->present = STDL_GetHz38400();
		r->ticsDone = r->present;
		r->vbl = (uint16_t)*(volatile uint32_t *)0x466;
		r->flipWait = (uint16_t)(vl_stdl_flipWaitAcc > 65535 ? 65535 : vl_stdl_flipWaitAcc);
		r->sx = (int16_t)scrlX;
		r->sy = (int16_t)scrlY;
		r->moves = vl_stdl_movesAcc;
		r->tics = r->ntiles = 0;
		r->paceWait = (uint16_t)(vl_stdl_paceWaitAcc > 65535 ? 65535 : vl_stdl_paceWaitAcc);
	}
	vl_stdl_paceWaitAcc = 0;
	vl_stdl_flipWaitAcc = 0;
	vl_stdl_movesAcc = 0;
	// In play the records are written out whenever they fill: a hitch,
	// but one between the windows measured.
	if (vl_stdl_nFrames >= VL_STDL_FRAMES && IN_DemoGetMode() == IN_Demo_Off)
		VL_STDL_FrameDump("play");
	{
		static uint32_t presents, lastMs, lastBlits, lastVbl;
		static uint16_t vblHist[6];
		{
			// How many VBLs apart the presents come: the cadence a player
			// sees, which an average frame rate hides.
			uint32_t vbl = *(volatile uint32_t *)0x466;
			uint32_t dv = vbl - lastVbl;
			vblHist[dv < 5 ? dv : 5]++;
			lastVbl = vbl;
		}
		if ((++presents & 63) == 0)
		{
			CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "CADENCE(64): 0:%u 1:%u 2:%u 3:%u 4:%u 5+:%u\n",
				vblHist[0], vblHist[1], vblHist[2], vblHist[3], vblHist[4], vblHist[5]);
			{
				static uint32_t l[5];
				CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "GLITCH(64): drawnshown %lu movedshown %lu longflips %lu latevbls %lu of %lu pace %d hold %d\n",
					(unsigned long)(vl_stdl_drawnShown - l[0]), (unsigned long)(vl_stdl_movedShown - l[1]),
					(unsigned long)(vl_stdl_longFlips - l[2]), (unsigned long)(sd_stdl_lateVbls - l[3]),
					(unsigned long)(sd_stdl_vbls - l[4]), vl_stdl_paceN, vl_stdl_paceHold);
				l[0] = vl_stdl_drawnShown;
				l[1] = vl_stdl_movedShown;
				l[2] = vl_stdl_longFlips;
				l[3] = sd_stdl_lateVbls;
				l[4] = sd_stdl_vbls;
			}
			memset(vblHist, 0, sizeof(vblHist));
			uint32_t now = STDL_GetTicks();
			uint32_t ms = now - lastMs;
			static uint32_t lastTics;
			uint32_t tics = SD_GetTimeCount();
			// The game clock should advance at 70Hz. tics*1000/ms is its
			// real rate: if it is low the whole game runs slow.
			CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "FPS: 64 frames in %lu ms = %lu.%02lu fps, %lu blits/frame, gameclock %lu.%luHz\n",
				(unsigned long)ms, ms ? (unsigned long)(6400000UL / ms / 100) : 0UL,
				ms ? (unsigned long)(6400000UL / ms % 100) : 0UL,
				(unsigned long)((vl_stdl_blits - lastBlits) / 64),
				ms ? (unsigned long)((tics - lastTics) * 1000UL / ms) : 0UL,
				ms ? (unsigned long)((tics - lastTics) * 10000UL / ms % 10) : 0UL);
			lastTics = tics;
			lastMs = now;
			lastBlits = vl_stdl_blits;
		}
	}
#endif

	if (scrlX < 0)
		scrlX = 0;
	if (scrlY < 0)
		scrlY = 0;

	// Which of the sixteen fine offsets this port actually asks for.
	// The failure mode to expect on real hardware is scrolling that
	// jumps a whole 16-pixel group with the fine offset stuck, and that
	// looks the same whether we never request a fine offset (our bug)
	// or request all sixteen and get none (the library's or the
	// hardware's). A bitmask of what was requested tells the two apart,
	// and staring at the screen cannot. 0xFFFF means all sixteen.
	{
		static uint16_t fineSeen;
		static uint16_t fineFrames;
		fineSeen |= (uint16_t)(1u << (scrlX & 15));
		if (++fineFrames == 256)
			CK_Cross_LogMessage(CK_LOG_MSG_NORMAL,
				"VL_STDL: fine scroll offsets requested in 256 frames: 0x%04X\n",
				(unsigned)fineSeen);
	}

	if (vl_stdl_copyPresent)
	{
		VL_STDL_CopyPresent(surf, scrlX, scrlY);
		return;
	}

	int shown = VL_STDL_ShownPage(surf);
	uint8_t *base = surf->page[shown]->pixels + scrlY * surf->stride + (scrlX >> 4) * 8;
	if (STDL_SetScrollWindow(base, surf->stride, scrlX & 15) < 0)
	{
		static bool warned = false;
		if (!warned)
		{
			warned = true;
			CK_Cross_LogMessage(CK_LOG_MSG_ERROR, "VL_STDL_Present: %s\n", STDL_GetError());
		}
		return;
	}
	// STDL's scroll slot is in the VBL queue now: the sound goes behind it.
	SD_STDL_RequeueVBL();
	// The old front page becomes the drawing target, but it stays on
	// screen until STDL has programmed the new window; the first write
	// to it waits (VL_STDL_Writable). Meanwhile the game gets on with its
	// tic accounting and logic.
	if (!singleBuffered)
		vl_stdl_flipPending = true;
}

static int VL_STDL_GetActiveBufferId(void *surface)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)surface;
	return surf->activePage;
}

static int VL_STDL_GetNumBuffers(void *surface)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)surface;
	return surf->pages;
}

// Copy the page on screen into the page being drawn. With one page
// there is nothing to copy, as in the SDL backends.
static void VL_STDL_SyncBuffers(void *surface)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)surface;
	if (surf->pages < 2)
		return;
	VL_STDL_Writable(surf);
	STDL_BlitSurface(surf->page[VL_STDL_ShownPage(surf)], NULL, surf->page[surf->activePage], NULL);
}

// Copy a rectangle of the page being drawn into the page on screen, so
// that both pages carry it.
static void VL_STDL_UpdateRect(void *surface, int x, int y, int w, int h)
{
	VL_STDL_Surface *surf = (VL_STDL_Surface *)surface;
	STDL_Rect srect, drect;
	if (surf->pages < 2)
		return;
	srect.x = (int16_t)x;
	srect.y = (int16_t)y;
	srect.w = (uint16_t)w;
	srect.h = (uint16_t)h;
	drect.x = (int16_t)x;
	drect.y = (int16_t)y;
	drect.w = 0;
	drect.h = 0;
	STDL_BlitSurface(surf->page[surf->activePage], &srect, surf->page[VL_STDL_ShownPage(surf)], &drect);
}

static void VL_STDL_FlushParams()
{
}

static void VL_STDL_WaitVBLs(int vbls)
{
	for (int i = 0; i < vbls; ++i)
		STDL_WaitVBL();
}

VL_Backend vl_stdl_backend =
	{
		/*.setVideoMode =*/&VL_STDL_SetVideoMode,
		/*.createSurface =*/&VL_STDL_CreateSurface,
		/*.destroySurface =*/&VL_STDL_DestroySurface,
		/*.getSurfaceMemUse =*/&VL_STDL_GetSurfaceMemUse,
		/*.getSurfaceDimensions =*/&VL_STDL_GetSurfaceDimensions,
		/*.refreshPaletteAndBorderColor =*/&VL_STDL_RefreshPaletteAndBorderColor,
		/*.surfacePGet =*/&VL_STDL_SurfacePGet,
		/*.surfaceRect =*/&VL_STDL_SurfaceRect,
		/*.surfaceRect_PM =*/&VL_STDL_SurfaceRect_PM,
		/*.surfaceToSurface =*/&VL_STDL_SurfaceToSurface,
		/*.surfaceToSelf =*/&VL_STDL_SurfaceToSelf,
		/*.unmaskedToSurface =*/&VL_STDL_UnmaskedToSurface,
		/*.unmaskedToSurface_PM =*/&VL_STDL_UnmaskedToSurface_PM,
		/*.maskedToSurface =*/&VL_STDL_MaskedToSurface,
		/*.maskedBlitToSurface =*/&VL_STDL_MaskedBlitToSurface,
		/*.bitToSurface =*/&VL_STDL_BitToSurface,
		/*.bitToSurface_PM =*/&VL_STDL_BitToSurface_PM,
		/*.bitXorWithSurface =*/&VL_STDL_BitXorWithSurface,
		/*.bitBlitToSurface =*/&VL_STDL_BitBlitToSurface,
		/*.bitInvBlitToSurface =*/&VL_STDL_BitInvBlitToSurface,
		/*.scrollSurface =*/&VL_STDL_ScrollSurface,
		/*.present =*/&VL_STDL_Present,
		/*.getActiveBufferId =*/&VL_STDL_GetActiveBufferId,
		/*.getNumBuffers =*/&VL_STDL_GetNumBuffers,
		/*.syncBuffers =*/&VL_STDL_SyncBuffers,
		/*.updateRect =*/&VL_STDL_UpdateRect,
		/*.flushParams =*/&VL_STDL_FlushParams,
		/*.waitVBLs =*/&VL_STDL_WaitVBLs};

VL_Backend *VL_Impl_GetBackend()
{
	return &vl_stdl_backend;
}
