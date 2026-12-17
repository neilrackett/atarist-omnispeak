/*
Omnispeak: A Commander Keen Reimplementation
Copyright (C) 2012 David Gow <david@ingeniumdigital.com>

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

//TODO: id_heads.h
#include "id_rf.h"
#include "id_ca.h"
#include "id_mm.h"
#include "id_ti.h"
#include "id_us.h"
#include "id_vh.h"
#include "id_vl.h"
#include "id_cfg.h"
#include "ck_cross.h"
#include "ck_ep.h"
#ifdef VL_STDL
#include "id_vl_stdl.h"
#include "id_vl_private.h"
#endif
#include "ck_play.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#ifdef CK_STDL_PROFILE
// Where a frame goes, in milliseconds per 64 frames. The phases match
// the calls in RF_Refresh below; "logic" is everything outside it.
#include <stdl/stdl.h>
static uint32_t rf_ph[11], rf_phLast, rf_phFrames;
// The same phases for the frame in hand, in STDL_GetHz38400 counts, for
// the per-frame records (VL_STDL_FrameNote).
static uint32_t rf_fph[11], rf_fphLast;
extern uint32_t ck_varLookups;
uint32_t CK_VAR_ProfileLookupLoop(uint32_t iters);
static bool rf_varsCalibrated;
static uint32_t rf_nTiles;
extern uint32_t vl_stdl_fast, vl_stdl_slow;
extern uint32_t sd_stdl_serviceMs, sd_stdl_serviceCalls;
extern struct
{
	int32_t size;
	int32_t block;
	uint32_t hash;
} sd_mush[32];
extern volatile uint32_t sd_mushCount;
#define RF_PH(i) do { uint32_t n = STDL_GetTicks(); rf_ph[i] += n - rf_phLast; rf_phLast = n; \
	uint32_t f = STDL_GetHz38400(); rf_fph[i] += f - rf_fphLast; rf_fphLast = f; } while (0)
#else
#define RF_PH(i)
#endif


// Maximum number of pages we can write to.
#define RF_MAX_BUFFERS 2

// The refresh manager (ID_RF) is the core of the game's smooth-scrolling
// engine. It renders tiles to an offscreen bufferand then blits from
// there to a screen buffer, which then has the sprites overlayed.
// John Carmack refers to this technique as 'Virtual Tile Refresh'.

// These buffers are all larger than the physical screen, and scroll
// tile-by-tile, not pixel by pixel. The smooth-scrolling effect
// is implemented by changing which part of the buffer is displayed.

// Scroll blocks prevent the camera from moving beyond a certain row/column
#define RF_MAX_SCROLLBLOCKS 6
static int rf_horzScrollBlocks[RF_MAX_SCROLLBLOCKS];
static int rf_vertScrollBlocks[RF_MAX_SCROLLBLOCKS];
static int rf_numHorzScrollBlocks;
static int rf_numVertScrollBlocks;

void *rf_tileBuffer;
//static void *rf_screenBuffer;
static int rf_mapWidthTiles;
static int rf_mapHeightTiles;

//Scroll variables
//static int rf_scrollXTile;
//static int rf_scrollYTile;
int rf_scrollXUnit;
int rf_scrollYUnit;
//static int rf_scrollX
int rf_scrollXMinUnit;
int rf_scrollYMinUnit;
int rf_scrollXMaxUnit;
int rf_scrollYMaxUnit;

#define RF_MAX_SPRITETABLEENTRIES 60
#define RF_NUM_SPRITE_Z_LAYERS 4

// Rectangle of previous sprite position.
typedef struct RF_SpriteEraser
{
	int pxX;
	int pxY;
	int pxW;
	int pxH;
} RF_SpriteEraser;

// Pool from which sprite draw entries are allocated.
RF_SpriteDrawEntry rf_spriteTable[RF_MAX_SPRITETABLEENTRIES];
// The sprite that is a solid block, if there is one (RF_SetSpriteOpaque).
static RF_SpriteDrawEntry *rf_opaqueSprite;
RF_SpriteDrawEntry *rf_freeSpriteTableEntry;

RF_SpriteDrawEntry *rf_firstSpriteTableEntry[RF_NUM_SPRITE_Z_LAYERS];
static int rf_numSpriteDraws;

int rf_freeSpriteEraserIndex[RF_MAX_BUFFERS] = {0};
RF_SpriteEraser rf_spriteErasers[RF_MAX_SPRITETABLEENTRIES * RF_MAX_BUFFERS];
// Animated tile management
// (This is hairy)

// A pointer (index into array when 32-bit) to this struct
// is stored in the info-plane of each animated tile.

typedef struct RF_AnimTileTimer
{
	int tileNumber;
	int timeToSwitch;
	// These are in Keen 6 only, used for emitting sounds (levels 6, 8)
	int tileWithSound;
	int numOfOnScreenTiles;
	int sound;
} RF_AnimTileTimer;

/*** Used for saved games compatibility ***/
static uint16_t RFL_ConvertAnimTileTimerIndexTo16BitOffset(int i)
{
	return CK_INT(ck_exe_animTileSize, 4) * i + CK_INT(ck_exe_animTilesOffset, 0x0000);
}

static int RFL_ConvertAnimTileTimer16BitOffsetToIndex(uint16_t offset)
{
	return (offset - CK_INT(ck_exe_animTilesOffset, 0x0000)) / CK_INT(ck_exe_animTileSize, 4);
}

typedef struct RF_OnscreenAnimTile
{
	int tileX;
	int tileY;
	int tile;
	int plane;
	int timerIndex;
	struct RF_OnscreenAnimTile *next;
	struct RF_OnscreenAnimTile *prev;
} RF_OnscreenAnimTile;
#define RF_MAX_ANIMTILETIMERS 180
#define RF_MAX_ONSCREENANIMTILES 90
#define RF_MAX_ANIM_LOOP 20

int rf_numAnimTileTimers;
RF_AnimTileTimer rf_animTileTimers[RF_MAX_ANIMTILETIMERS];

RF_OnscreenAnimTile rf_onscreenAnimTiles[RF_MAX_ONSCREENANIMTILES];
RF_OnscreenAnimTile *rf_firstOnscreenAnimTile, *rf_freeOnscreenAnimTile;

// The minimum number of ticks permitted per frame.
// Defaults to 2 (35Hz).
int rf_minTics = 1;
// Maximum number of ticks permitted per frame.
// Defaults to 5 (14Hz)
int rf_maxTics = 5;
// Number of ticks per frame during demo record/playback.
// Must be 3 (23Hz) for demo compatibility.
int rf_demoTics = 3;
#ifdef CK_STDL_PROFILE
// Profiling: demos run without waiting for their tics, so frames come as
// fast as the work allows, as in play, while the game does the same.
static int rf_demoFree;
#endif

// Block dirty state
#define RF_BUFFER_SIZE (RF_BUFFER_WIDTH_TILES * RF_BUFFER_HEIGHT_TILES)
uint8_t rf_dirtyBlocks[RF_MAX_BUFFERS][RF_BUFFER_SIZE];

// The cells marked since this page was last cleared, so RFL_UpdateTiles
// and RFL_RenderForeTiles can walk what changed rather than scanning all
// 294 every frame. A typical frame marks about a dozen; the scans cost
// more than the copies they were looking for. Entries are appended only
// on the 0 -> non-zero transition, so there are no duplicates; a cell
// later set back to 0 stays listed and is skipped by the value test,
// which keeps marking clean cheap.
//
// The list holds offsets into rf_dirtyBlocks, not (x, y). A scroll by a
// whole tile rotates the dirty-block pages (rf_dirtyBufferOffset) so
// that each mark stays with its cell's content, which the backend moves
// on every page. A mark made for the other page before such a scroll is
// for another (x, y) after it; listed as (x, y), the walk looked up the
// wrong cell, skipped it, and that page kept the old picture. An
// animated tile then showed one frame on one page and the next on the
// other, and flickered until its next step happened to land on both.
static uint16_t rf_dirtyList[RF_MAX_BUFFERS][RF_BUFFER_SIZE];
static uint16_t rf_dirtyCount[RF_MAX_BUFFERS];

// The buffer cell at each index of an unrotated page: tables, as a
// division by the width costs the 68000 more than the copy it finds.
static uint8_t rf_cellX[RF_BUFFER_SIZE], rf_cellY[RF_BUFFER_SIZE];

// An offset added to the dirty block buffer to account for scrolling.
int rf_dirtyBufferOffset = 0;

// The buffer cell a dirty-block offset belongs to under the current
// rotation: the inverse of RFL_DirtyOffset.
static inline int RFL_DirtyCell(int offset)
{
	int cell = offset - rf_dirtyBufferOffset;
	if (cell < 0)
		cell += RF_BUFFER_SIZE;
	return cell;
}

// Index of tile (x, y) in a dirty-block page. rf_dirtyBufferOffset is
// kept in [0, RF_BUFFER_SIZE) by RF_Reposition, so the rotation wraps
// with a compare and a subtract; the modulo this replaces was a 32-bit
// library division on the 68000 and ran hundreds of times a frame.
// Inlined, so callers walking a row can still avoid the call entirely.
static inline int RFL_DirtyOffset(int x, int y)
{
	int offset = (y * RF_BUFFER_WIDTH_TILES + x) + rf_dirtyBufferOffset;
	if (offset >= RF_BUFFER_SIZE)
		offset -= RF_BUFFER_SIZE;
	return offset;
}

// The list and the byte array must agree: every cell whose value goes
// non-zero has to be listed, or the passes that walk the list will not
// see it. Both the direct writers below and RFL_MarkBlockDirty go
// through this.
static inline void RFL_PushDirty(int page, int offset)
{
	if (rf_dirtyCount[page] < RF_BUFFER_SIZE)
		rf_dirtyList[page][rf_dirtyCount[page]++] = (uint16_t)offset;
}

// Marks a cell 1 on all of pages pages: RFL_MarkBlockDirty(x, y, 1, -1)
// for callers marking a row or column of cells, which read the page
// count through the backend once rather than once a cell.
static inline void RFL_MarkBlockDirtyAll(int x, int y, int pages)
{
	if (x >= RF_BUFFER_WIDTH_TILES || y >= RF_BUFFER_HEIGHT_TILES)
		return;
	int offset = RFL_DirtyOffset(x, y);
	for (int page = 0; page < pages; ++page)
	{
		if (!rf_dirtyBlocks[page][offset])
			RFL_PushDirty(page, offset);
		rf_dirtyBlocks[page][offset] = 1;
	}
}

void RFL_MarkBlockDirty(int x, int y, int val, int page)
{
	if (x >= RF_BUFFER_WIDTH_TILES || y >= RF_BUFFER_HEIGHT_TILES)
		return;
	int offset = RFL_DirtyOffset(x, y);
	if (page == -1)
	{
		// Every page, without recursing and without re-reading the
		// buffer count through the backend on each iteration.
		int pages = VL_GetNumBuffers();
		for (int _page = 0; _page < pages; ++_page)
		{
			if (val && !rf_dirtyBlocks[_page][offset])
				RFL_PushDirty(_page, offset);
			rf_dirtyBlocks[_page][offset] = val;
		}
	}
	else
	{
		if (val && !rf_dirtyBlocks[page][offset])
			RFL_PushDirty(page, offset);
		rf_dirtyBlocks[page][offset] = val;
	}
}

uint8_t RFL_IsBlockDirty(int x, int y, int page)
{
	if (x >= RF_BUFFER_WIDTH_TILES || y >= RF_BUFFER_HEIGHT_TILES)
		return 0;
	if (page == -1)
		page = VL_GetActiveBuffer();

	return rf_dirtyBlocks[page][RFL_DirtyOffset(x, y)];
}

void RF_SetScrollBlock(int tileX, int tileY, bool vertical)
{
	if (!vertical)
	{
		if (rf_numHorzScrollBlocks == RF_MAX_SCROLLBLOCKS)
			Quit("RF_SetScrollBlock: Too many horizontal scroll blocks");
		rf_horzScrollBlocks[rf_numHorzScrollBlocks] = tileX;
		rf_numHorzScrollBlocks++;
	}
	else
	{
		if (rf_numVertScrollBlocks == RF_MAX_SCROLLBLOCKS)
			Quit("RF_SetScrollBlock: Too many vertical scroll blocks");
		rf_vertScrollBlocks[rf_numVertScrollBlocks] = tileY;
		rf_numVertScrollBlocks++;
	}
}

void RFL_SetupOnscreenAnimList()
{
	rf_freeOnscreenAnimTile = rf_onscreenAnimTiles;

	for (int i = 0; i < RF_MAX_ONSCREENANIMTILES - 1; ++i)
	{
		rf_onscreenAnimTiles[i].next = &rf_onscreenAnimTiles[i + 1];
	}

	rf_onscreenAnimTiles[RF_MAX_ONSCREENANIMTILES - 1].next = 0;

	rf_firstOnscreenAnimTile = 0;

	if (ck_currentEpisode->ep == EP_CK6)
		for (RF_AnimTileTimer *animTileTimer = rf_animTileTimers; animTileTimer->tileNumber; ++animTileTimer)
			animTileTimer->numOfOnScreenTiles = 0;
}

void RFL_SetupSpriteTable()
{
	rf_freeSpriteTableEntry = rf_spriteTable;
	rf_numSpriteDraws = 0;
	rf_opaqueSprite = 0;

	for (int i = 0; i < RF_MAX_SPRITETABLEENTRIES - 1; ++i)
	{
		rf_spriteTable[i].next = &rf_spriteTable[i + 1];
		rf_spriteTable[i + 1].prevNextPtr = &(rf_spriteTable[i].next);
	}

	rf_spriteTable[RF_MAX_SPRITETABLEENTRIES - 1].next = 0;

	for (int i = 0; i < RF_NUM_SPRITE_Z_LAYERS; ++i)
	{
		rf_firstSpriteTableEntry[i] = 0;
	}
}

// Some Keen 6 specific function

void RFL_MarkTileWithSound(RF_AnimTileTimer *animTileTimer, int tile)
{
	// FIXME: Define the sounds in ck6_misc.c?
	static const uint16_t tilesWithSounds[4] = {0x8868, 0x88a0, 58, 59};
	for (int i = 0; i < 2; ++i)
		if (tile == tilesWithSounds[i])
		{
			animTileTimer->tileWithSound = tile;
			animTileTimer->sound = tilesWithSounds[i + 2];
			return;
		}
}

void RF_MarkTileGraphics()
{
	memset(rf_animTileTimers, 0, sizeof(rf_animTileTimers));
	rf_numAnimTileTimers = 0;
	// WARNING: As in the original codebase, the given variable is NOT initialized.
	// This may lead to undefined behaviors in calls to RFL_MarkTileWithSound,
	// although they aren't reproduced in vanilla Keen 6 in practice.
	int i;
	for (int tileY = 0; tileY < rf_mapHeightTiles; ++tileY)
	{
		for (int tileX = 0; tileX < rf_mapWidthTiles; ++tileX)
		{
			bool needNewTimer = true;
			int backTile = CA_TileAtPos(tileX, tileY, 0);

			CA_MarkGrChunk(ca_gfxInfoE.offTiles16 + backTile);
			if (TI_BackAnimTile(backTile))
			{
				if (TI_BackAnimTime(backTile))
				{
					// Is the info-plane free?
					// It doesn't need to be.  A spawn-code can be placed over an animating tile
					// and the map will operate properly
#if 0
					if (CA_mapPlanes[2][tileY*rf_mapWidthTiles+tileX])
						Quit("RF_MarkTileGraphics: Info plane above animated bg tile in use.");
#endif

					for (i = 0; i < rf_numAnimTileTimers; ++i)
					{
						if (rf_animTileTimers[i].tileNumber == backTile)
						{
							// Add the timer index to the info-plane
							CA_SetTileAtPos(tileX, tileY, 2, RFL_ConvertAnimTileTimerIndexTo16BitOffset(i));
							needNewTimer = false;
							break;
						}
					}

					if (needNewTimer)
					{
						if (i >= RF_MAX_ANIMTILETIMERS)
							Quit("RF_MarkTileGraphics: Too many unique animations");

						RF_AnimTileTimer *animTileTimer = &rf_animTileTimers[i];
						animTileTimer->tileNumber = backTile;
						animTileTimer->timeToSwitch = TI_BackAnimTime(backTile);
						if (ck_currentEpisode->ep == EP_CK6)
						{
							animTileTimer->numOfOnScreenTiles = 0;
							animTileTimer->sound = -1;
						}
						CA_SetTileAtPos(tileX, tileY, 2, RFL_ConvertAnimTileTimerIndexTo16BitOffset(i));
						rf_numAnimTileTimers++;
					}
					else
						continue;
				}

				if (ck_currentEpisode->ep == EP_CK6)
					RFL_MarkTileWithSound(&rf_animTileTimers[i], backTile);
				// Mark all tiles in the animation loop to be cached.
				int animLength = 0;
				int nextTileOffset = TI_BackAnimTile(backTile);
				int nextTile = backTile + nextTileOffset;
				while (nextTileOffset && (nextTile != backTile))
				{
					if (ck_currentEpisode->ep == EP_CK6)
						RFL_MarkTileWithSound(&rf_animTileTimers[i], nextTile);
					CA_MarkGrChunk(ca_gfxInfoE.offTiles16 + nextTile);
					nextTileOffset = TI_BackAnimTile(nextTile);
					nextTile += nextTileOffset;
					if (++animLength > RF_MAX_ANIM_LOOP)
					{
						Quit("RF_MarkTileGraphics: Unending background animation");
					}
				}
			}
		}
	}
	for (int tileY = 0; tileY < rf_mapHeightTiles; ++tileY)
	{
		for (int tileX = 0; tileX < rf_mapWidthTiles; ++tileX)
		{
			bool needNewTimer = true;
			int foreTile = CA_TileAtPos(tileX, tileY, 1);

			CA_MarkGrChunk(ca_gfxInfoE.offTiles16m + foreTile);
			if (TI_ForeAnimTile(foreTile))
			{
				if (TI_ForeAnimTime(foreTile))
				{
					// Is the info-plane free?
					//if (CA_mapPlanes[2][tileY*rf_mapWidthTiles+tileX])
					//	Quit("RF_MarkTileGraphics: Info plane above animated fg tile in use.");

					for (i = 0; i < rf_numAnimTileTimers; ++i)
					{
						if (rf_animTileTimers[i].tileNumber == (foreTile | 0x8000))
						{
							// Add the timer index to the info-plane
							CA_SetTileAtPos(tileX, tileY, 2, RFL_ConvertAnimTileTimerIndexTo16BitOffset(i));
							needNewTimer = false;
							break;
						}
					}

					if (needNewTimer)
					{
						if (i >= RF_MAX_ANIMTILETIMERS)
							Quit("RF_MarkTileGraphics: Too many unique animations");

						RF_AnimTileTimer *animTileTimer = &rf_animTileTimers[i];
						animTileTimer->tileNumber = foreTile | 0x8000;
						animTileTimer->timeToSwitch = TI_ForeAnimTime(foreTile);
						if (ck_currentEpisode->ep == EP_CK6)
						{
							animTileTimer->numOfOnScreenTiles = 0;
							animTileTimer->sound = -1;
						}
						CA_SetTileAtPos(tileX, tileY, 2, RFL_ConvertAnimTileTimerIndexTo16BitOffset(i));
						rf_numAnimTileTimers++;
					}
					else
						continue;
				}
				if (ck_currentEpisode->ep == EP_CK6)
					RFL_MarkTileWithSound(&rf_animTileTimers[i], foreTile | 0x8000);

				// Mark all tiles in the animation loop to be cached.
				int animLength = 0;
				int nextTileOffset = TI_ForeAnimTile(foreTile);
				int nextTile = foreTile + nextTileOffset;
				while (nextTileOffset && (nextTile != foreTile))
				{
					if (ck_currentEpisode->ep == EP_CK6)
						RFL_MarkTileWithSound(&rf_animTileTimers[i], nextTile | 0x8000);
					CA_MarkGrChunk(ca_gfxInfoE.offTiles16m + nextTile);
					nextTileOffset = TI_ForeAnimTile(nextTile);
					nextTile += nextTileOffset;
					if (++animLength > RF_MAX_ANIM_LOOP)
					{
						Quit("RF_MarkTileGraphics: Unending foreground animation");
					}
				}
			}
		}
	}
}

void RFL_CheckForAnimTile(int tileX, int tileY)
{
	int backTile = CA_TileAtPos(tileX, tileY, 0);
	int foreTile = CA_TileAtPos(tileX, tileY, 1);

	if (TI_BackAnimTile(backTile) != 0 && TI_BackAnimTime(backTile) != 0)
	{
		if (!rf_freeOnscreenAnimTile)
			Quit("RFL_CheckForAnimTile: No free spots in tilearray!");

		RF_OnscreenAnimTile *ost = rf_freeOnscreenAnimTile;
		rf_freeOnscreenAnimTile = rf_freeOnscreenAnimTile->next;

		ost->tileX = tileX;
		ost->tileY = tileY;
		ost->tile = backTile;
		ost->plane = 0;
		ost->timerIndex = RFL_ConvertAnimTileTimer16BitOffsetToIndex(CA_TileAtPos(tileX, tileY, 2));
		if (ck_currentEpisode->ep == EP_CK6)
			++rf_animTileTimers[ost->timerIndex].numOfOnScreenTiles;

		ost->next = rf_firstOnscreenAnimTile;
		ost->prev = 0;
		rf_firstOnscreenAnimTile = ost;
	}

	if (TI_ForeAnimTile(foreTile) != 0 && TI_ForeAnimTime(foreTile) != 0)
	{
		if (!rf_freeOnscreenAnimTile)
			Quit("RFL_CheckForAnimTile: No free spots in tilearray!");

		RF_OnscreenAnimTile *ost = rf_freeOnscreenAnimTile;
		rf_freeOnscreenAnimTile = rf_freeOnscreenAnimTile->next;

		ost->tileX = tileX;
		ost->tileY = tileY;
		ost->tile = foreTile;
		ost->plane = 1;
		ost->timerIndex = RFL_ConvertAnimTileTimer16BitOffsetToIndex(CA_TileAtPos(tileX, tileY, 2));
		if (ck_currentEpisode->ep == EP_CK6)
			++rf_animTileTimers[ost->timerIndex].numOfOnScreenTiles;

		ost->prev = 0;
		ost->next = rf_firstOnscreenAnimTile;
		rf_firstOnscreenAnimTile = ost;
	}
}

void RFL_RemoveAnimRect(int tileX, int tileY, int tileW, int tileH)
{
	RF_OnscreenAnimTile *ost, *prev;

	prev = 0;
	ost = rf_firstOnscreenAnimTile;

	while (ost)
	{
		if ((ost->tileX >= tileX && ost->tileX < (tileX + tileW)) && (ost->tileY >= tileY && ost->tileY < (tileY + tileH)))
		{
			if (ck_currentEpisode->ep == EP_CK6)
				--rf_animTileTimers[ost->timerIndex].numOfOnScreenTiles;
			RF_OnscreenAnimTile *obsolete = ost;
			if (prev)
				prev->next = ost->next;
			else
				rf_firstOnscreenAnimTile = ost->next;
			ost = (prev) ? prev : rf_firstOnscreenAnimTile;
			obsolete->next = rf_freeOnscreenAnimTile;
			rf_freeOnscreenAnimTile = obsolete;
			continue;
		}
		prev = ost;
		ost = ost->next;
	}
}

void RFL_RemoveAnimCol(int tileX)
{
	RF_OnscreenAnimTile *ost, *prev;

	prev = 0;
	ost = rf_firstOnscreenAnimTile;

	while (ost)
	{
		if (ost->tileX == tileX)
		{
			if (ck_currentEpisode->ep == EP_CK6)
				--rf_animTileTimers[ost->timerIndex].numOfOnScreenTiles;
			RF_OnscreenAnimTile *obsolete = ost;
			if (prev)
				prev->next = ost->next;
			else
				rf_firstOnscreenAnimTile = ost->next;
			ost = (prev) ? prev : rf_firstOnscreenAnimTile;
			obsolete->next = rf_freeOnscreenAnimTile;
			rf_freeOnscreenAnimTile = obsolete;
			continue;
		}
		prev = ost;
		ost = ost->next;
	}
}

void RFL_RemoveAnimRow(int tileY)
{
	RF_OnscreenAnimTile *ost, *prev;

	prev = 0;

	ost = rf_firstOnscreenAnimTile;

	while (ost)
	{
		if (ost->tileY == tileY)
		{
			if (ck_currentEpisode->ep == EP_CK6)
				--rf_animTileTimers[ost->timerIndex].numOfOnScreenTiles;
			RF_OnscreenAnimTile *obsolete = ost;
			if (prev)
				prev->next = ost->next;
			else
				rf_firstOnscreenAnimTile = ost->next;
			ost = (prev) ? prev : rf_firstOnscreenAnimTile;
			obsolete->next = rf_freeOnscreenAnimTile;
			rf_freeOnscreenAnimTile = obsolete;
			continue;
		}
		prev = ost;
		ost = ost->next;
	}
}

void RFL_AnimateTiles()
{
	// Update the timers.

	// One call, not one per timer.
	int16_t spriteSync = SD_GetSpriteSync();
	for (int i = 0; i < rf_numAnimTileTimers; ++i)
	{
		rf_animTileTimers[i].timeToSwitch -= spriteSync;

		if (rf_animTileTimers[i].timeToSwitch <= 0)
		{
			if (rf_animTileTimers[i].tileNumber & 0x8000)
			{
				int tile = rf_animTileTimers[i].tileNumber & ~0x8000;
				tile += TI_ForeAnimTile(tile);
				rf_animTileTimers[i].timeToSwitch += TI_ForeAnimTime(tile);
				rf_animTileTimers[i].tileNumber = tile | 0x8000;
			}
			else
			{
				int tile = rf_animTileTimers[i].tileNumber;
				tile += TI_BackAnimTile(tile);
				rf_animTileTimers[i].timeToSwitch += TI_BackAnimTime(tile);
				rf_animTileTimers[i].tileNumber = tile;
			}

			if (ck_currentEpisode->ep == EP_CK6)
				if (rf_animTileTimers[i].numOfOnScreenTiles && (rf_animTileTimers[i].tileNumber == rf_animTileTimers[i].tileWithSound) && (rf_animTileTimers[i].sound != (uint16_t)-1))
					SD_PlaySound(rf_animTileTimers[i].sound);
		}
	}

	// Update the onscreen tiles.
	for (RF_OnscreenAnimTile *ost = rf_firstOnscreenAnimTile; ost; ost = ost->next)
	{
		int tile = rf_animTileTimers[ost->timerIndex].tileNumber & ~0x8000;
		if (tile != ost->tile)
		{
			ost->tile = tile;
			int screenTileX = ost->tileX - RF_UnitToTile(rf_scrollXUnit);
			int screenTileY = ost->tileY - RF_UnitToTile(rf_scrollYUnit);

			if (screenTileX < 0 || screenTileX > RF_BUFFER_WIDTH_TILES || screenTileY < 0 || screenTileY > RF_BUFFER_HEIGHT_TILES)
			{
				//printf("Out of bounds: %d, %d (sc: %d,%d) (tl: %d,%d,%d):%d\n", screenTileX, screenTileY,
				//	rf_scrollXUnit >> 8, rf_scrollYUnit >> 8, ost->tileX, ost->tileY,ost->plane, ost->tile);
				Quit("RFL_AnimateTiles: Out of bounds!");
			}

			CA_SetTileAtPos(ost->tileX, ost->tileY, ost->plane, tile);

			RF_RenderTile16(screenTileX, screenTileY, CA_TileAtPos(ost->tileX, ost->tileY, 0));
			RF_RenderTile16m(screenTileX, screenTileY, CA_TileAtPos(ost->tileX, ost->tileY, 1));
			RFL_MarkBlockDirty(screenTileX, screenTileY, 1, -1);
		}
	}
}

void (*rf_drawFunc)(void);

void RF_SetDrawFunc(void (*func)(void))
{
	rf_drawFunc = func;
}

void RF_Startup()
{
	for (int y = 0; y < RF_BUFFER_HEIGHT_TILES; ++y)
		for (int x = 0; x < RF_BUFFER_WIDTH_TILES; ++x)
		{
			rf_cellX[y * RF_BUFFER_WIDTH_TILES + x] = (uint8_t)x;
			rf_cellY[y * RF_BUFFER_WIDTH_TILES + x] = (uint8_t)y;
		}

	// Create the tile backing buffer
	// Declared as a frame buffer because the engine scrolls it: a backend
	// may then lay it out so scrolling can move its origin rather than
	// its contents. Backends that do not care ignore the usage.
	rf_tileBuffer = VL_CreateSurfaceUsage(RF_BUFFER_WIDTH_PIXELS, RF_BUFFER_HEIGHT_PIXELS,
		VL_SurfaceUsage_FrameBuffer);
	rf_minTics = CFG_GetConfigInt("rf_minTics", 2);
	rf_maxTics = CFG_GetConfigInt("rf_maxTics", 5);
	rf_demoTics = CFG_GetConfigInt("rf_demoTics", 3);
#ifdef CK_STDL_PROFILE
	rf_demoFree = CFG_GetConfigInt("rf_demoFree", 0);
#endif

	CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "RF_Startup: tileBuffer = (%d×%d), minTics = %d, maxTics = %d, demoTics = %d\n", RF_BUFFER_WIDTH_PIXELS, RF_BUFFER_HEIGHT_PIXELS, rf_minTics, rf_maxTics, rf_demoTics);
}

void RF_Shutdown()
{
	VL_DestroySurface(rf_tileBuffer);
}

// TODO: More to change? Also, originally mapNum is a global variable.
void RF_NewMap(void)
{
	rf_mapWidthTiles = CA_GetMapWidth();
	rf_mapHeightTiles = CA_GetMapHeight();
	rf_scrollXMinUnit = 0x0200; //Two-tile wide border around map
	rf_scrollYMinUnit = 0x0200;
	rf_scrollXMaxUnit = RF_TileToUnit(CA_GetMapWidth() - RF_SCREEN_WIDTH_TILES - 2);
	rf_scrollYMaxUnit = RF_TileToUnit(CA_GetMapHeight() - RF_SCREEN_HEIGHT_TILES - 2);

	CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "RF_NewMap: Initialising map %d (%d×%d)\n",ca_mapOn, rf_mapWidthTiles, rf_mapHeightTiles);

	// Reset the scroll-blocks
	rf_numVertScrollBlocks = rf_numHorzScrollBlocks = 0;

	RFL_SetupOnscreenAnimList();
	RFL_SetupSpriteTable();
	//RF_MarkTileGraphics();

	for (int page = 0; page < VL_GetNumBuffers(); ++page)
		rf_freeSpriteEraserIndex[page] = 0;

	// Set-up a two-tile wide border
	RF_SetScrollBlock(0, 1, true);
	RF_SetScrollBlock(0, CA_GetMapHeight()- 2, true);
	RF_SetScrollBlock(1, 0, false);
	RF_SetScrollBlock(CA_GetMapWidth() - 2, 0, false);

	SD_SetLastTimeCount(SD_GetTimeCount());
	SD_SetSpriteSync(1);
}

#ifdef VL_STDL
// A tile's chunk straight from the cache's table. CA_GetGrChunk is for
// a chunk that is out of range or not cached, which a tile in view
// never is (RF_MarkTileGraphics caches the level's), so only a missing
// one goes through it, for its checks, warning and caching.
static inline void *RFL_TileChunk(int base, int tile, const char *what, bool required)
{
	unsigned chunk = (unsigned)(base + tile);
	void *p = chunk < CA_MAX_GRAPH_CHUNKS ? ca_graphChunks[chunk] : NULL;
	return p ? p : CA_GetGrChunk(base, tile, what, required);
}
#endif

void RF_RenderTile16(int x, int y, int tile)
{
#ifdef VL_STDL
	void *src = RFL_TileChunk(ca_gfxInfoE.offTiles16, tile, "Tile16", false);
#else
	void *src = CA_GetGrChunk(ca_gfxInfoE.offTiles16, tile, "Tile16", false);
#endif

	// Some levels, notably Keen 6's "Guard Post 3" use empty background tiles (i.e. tiles with offset
	// FFFFFF in EGAHEAD). CA_CacheGrChunk() leaves these as NULL pointers. As we'd otherwise crash,
	// we just skip rendering these (though the possibility is there to use hardcoded null pointer data
	// as with F10+Y). At least in this case, the tile is hidden anyway, so it doesn't matter.
	if (!src)
		return;

#ifdef VL_STDL
	const void *none = NULL;
	VL_STDL_TileRun(rf_tileBuffer, x * 16, y * 16, 0, 0, (const void *const *)&src, &none, 1);
#else
	VL_UnmaskedToSurface(src, rf_tileBuffer, x * 16, y * 16, 16, 16);
#endif
}

void RF_RenderTile16m(int x, int y, int tile)
{
	if (!tile)
		return;
#ifdef VL_STDL
	VL_STDL_Tile16m(rf_tileBuffer, x * 16, y * 16, RFL_TileChunk(ca_gfxInfoE.offTiles16m, tile, "Tile16m", true));
#else
	VL_MaskedBlitToSurface(CA_GetGrChunk(ca_gfxInfoE.offTiles16m, tile, "Tile16m", true), rf_tileBuffer, x * 16, y * 16, 16, 16);
#endif
}

void RF_ForceRefresh(void)
{
	RF_Reposition(rf_scrollXUnit, rf_scrollYUnit);
	RF_Refresh();
	RF_Refresh();
}

/*
 * Copy a rectangle of tiles, in all planes, from one source coordinate on the map
 * to another destination coordinate
 */
void RF_ReplaceTileBlock(int srcx, int srcy, int destx, int desty, int width, int height)
{
	int tx, ty;

	RFL_RemoveAnimRect(destx, desty, width, height);

	for (ty = 0; ty < height; ty++)
	{
		for (tx = 0; tx < width; tx++)
		{
			bool different;
			int screenX, screenY;

			uint16_t src_bgtile = CA_TileAtPos(srcx + tx, srcy + ty, 0);
			uint16_t src_fgtile = CA_TileAtPos(srcx + tx, srcy + ty, 1);
			uint16_t src_infotile = CA_TileAtPos(srcx + tx, srcy + ty, 2);
			uint16_t dst_bgtile = CA_TileAtPos(destx + tx, desty + ty, 0);
			uint16_t dst_fgtile = CA_TileAtPos(destx + tx, desty + ty, 1);
			uint16_t dst_infotile = CA_TileAtPos(destx + tx, desty + ty, 2);

			// Check if there is a different tile being copied
			if (dst_bgtile != src_bgtile || dst_fgtile != src_fgtile ||
				dst_infotile != src_infotile)
			{
				CA_SetTileAtPos(destx + tx, desty + ty, 0, src_bgtile);
				CA_SetTileAtPos(destx + tx, desty + ty, 1, src_fgtile);
				CA_SetTileAtPos(destx + tx, desty + ty, 2, src_infotile);
				different = true;
			}
			else
			{
				different = false;
			}

			// If the tile is onscreen...
			screenX = destx + tx - RF_UnitToTile(rf_scrollXUnit);
			screenY = desty + ty - RF_UnitToTile(rf_scrollYUnit);
			if (screenX >= 0 && screenY >= 0 && screenY < RF_BUFFER_HEIGHT_TILES && screenX < RF_BUFFER_WIDTH_TILES)
			{
				// Redraw it if it's different.
				if (different)
				{
					RFL_MarkBlockDirty(screenX, screenY, 1, -1);
					RF_RenderTile16(screenX, screenY, src_bgtile);
					RF_RenderTile16m(screenX, screenY, src_fgtile);
				}
				// And check it for animations.
				RFL_CheckForAnimTile(destx + tx, desty + ty);
			}
		}
	}
}

void RF_ReplaceTiles(uint16_t *tilePtr, int plane, int dstX, int dstY, int width, int height)
{
	RFL_RemoveAnimRect(dstX, dstY, width, height);

	for (int y = 0; y < height; ++y)
	{
		for (int x = 0; x < width; ++x)
		{
			int dstTileX = dstX + x;
			int dstTileY = dstY + y;

			int tileScreenX = dstTileX - RF_UnitToTile(rf_scrollXUnit);
			int tileScreenY = dstTileY - RF_UnitToTile(rf_scrollYUnit);
			int oldTile = CA_TileAtPos(dstTileX, dstTileY, plane);
			int newTile = tilePtr[y * width + x];
			// Update the tile on the map.
			if (oldTile != newTile)
			{
				CA_SetTileAtPos(dstTileX, dstTileY, plane, newTile);
			}
			// If the tile is onscreen...
			if (tileScreenX >= 0 && tileScreenX < RF_BUFFER_WIDTH_TILES &&
				tileScreenY >= 0 && tileScreenY < RF_BUFFER_HEIGHT_TILES)
			{
				// Redraw it if it has changed.
				if (oldTile != newTile)
				{
					RFL_MarkBlockDirty(tileScreenX, tileScreenY, 1, -1);
					RF_RenderTile16(tileScreenX, tileScreenY, CA_TileAtPos(dstTileX, dstTileY, 0));
					RF_RenderTile16m(tileScreenX, tileScreenY, CA_TileAtPos(dstTileX, dstTileY, 1));
				}
				// And check it for animations.
				RFL_CheckForAnimTile(dstTileX, dstTileY);
			}
		}
	}
}

void RFL_RenderForeTiles()
{
	int scrollXtile = RF_UnitToTile(rf_scrollXUnit);
	int scrollYtile = RF_UnitToTile(rf_scrollYUnit);
#ifndef ALWAYS_REDRAW
	// Only cells marked 3 (a sprite was drawn over them) need their
	// foreground tile put back, and a frame marks about a dozen. This
	// used to look at all 294 to find them.
	int page = VL_GetActiveBuffer();
	const uint8_t *dirty = rf_dirtyBlocks[page];
	int n = rf_dirtyCount[page];

	for (int i = 0; i < n; ++i)
	{
		int offset = rf_dirtyList[page][i];
		int cell, bufferX, bufferY, stx, sty, tile;

		if (dirty[offset] != 3)
			continue;
		cell = RFL_DirtyCell(offset);
		bufferX = rf_cellX[cell];
		bufferY = rf_cellY[cell];
		stx = bufferX + scrollXtile;
		sty = bufferY + scrollYtile;
		tile = CA_TileAtPos(stx, sty, 1);
		if (!tile)
			continue;
		if (!(TI_ForeMisc(tile) & 0x80))
			continue;
#ifdef VL_STDL
		VL_STDL_Tile16m(vl_emuegavgaadapter.screen, RF_TileToPixel(bufferX), RF_TileToPixel(bufferY),
			RFL_TileChunk(ca_gfxInfoE.offTiles16m, tile, "Tile16m", true));
#else
		VL_MaskedBlitToScreen(CA_GetGrChunk(ca_gfxInfoE.offTiles16m, tile, "Tile16m", true),
			RF_TileToPixel(bufferX), RF_TileToPixel(bufferY), 16, 16);
#endif
	}
#else
	for (int stx = scrollXtile; stx < scrollXtile + RF_BUFFER_WIDTH_TILES; ++stx)
	{
		for (int sty = scrollYtile; sty < scrollYtile + RF_BUFFER_HEIGHT_TILES; ++sty)
		{
			int tile = CA_TileAtPos(stx, sty, 1);
			if (!tile)
				continue;
			if (!(TI_ForeMisc(tile) & 0x80))
				continue;
			VL_MaskedBlitToScreen(CA_GetGrChunk(ca_gfxInfoE.offTiles16m, tile, "Tile16m", true),
				RF_TileToPixel(stx - scrollXtile), RF_TileToPixel(sty - scrollYtile), 16, 16);
		}
	}
#endif
}


#ifdef VL_STDL
// Background and foreground tiles composited, for the tiles a scroll
// brings in: most have a foreground tile, and merging one under its
// mask costs the 68000 two and a half times copying the background,
// but a level repeats the same few hundred pairs. Direct-mapped on the
// pair; an entry is the tile buffer's 16 rows of 8 bytes, exactly what
// drawing the two in turn leaves there, so the pixels are the same.
// Entries hold across maps, until a tile's graphics are loaded again or
// rewritten (RF_ForgetComposites).
#define RF_COMPOSITES 256
static uint32_t rf_compositeKey[RF_COMPOSITES];
static uint8_t rf_composite[RF_COMPOSITES][128];
static bool rf_compositesReady;
// A run's tiles are composited before any is drawn, so a slot one of
// them uses must not be taken by another: each slot notes the run that
// last used it, and a tile whose slot this run has already used is
// composited into the run's scratch space instead.
static uint16_t rf_compositeRun[RF_COMPOSITES];
static uint16_t rf_runId;
static uint8_t rf_compositeScratch[RF_BUFFER_WIDTH_TILES][128];

void RF_ForgetComposites(void)
{
	rf_compositesReady = false;
}

// The composite of tiles back and fore (chunks bg and fg) for the ith
// tile of the current run.
static const void *RFL_Composite(int i, uint16_t back, uint16_t fore, const void *bg, const void *fg)
{
	uint32_t key = ((uint32_t)back << 16) | fore;
	unsigned slot = (uint16_t)(back * 0x9E37u + fore * 0x79B9u) >> 8;
	slot &= RF_COMPOSITES - 1;
	if (rf_compositeKey[slot] != key)
	{
		if (rf_compositeRun[slot] == rf_runId)
		{
			VL_STDL_ComposeTile(rf_compositeScratch[i], bg, fg);
			return rf_compositeScratch[i];
		}
		VL_STDL_ComposeTile(rf_composite[slot], bg, fg);
		rf_compositeKey[slot] = key;
	}
	rf_compositeRun[slot] = rf_runId;
	return rf_composite[slot];
}

// Brings n tiles of the map into the tile buffer, from map tile (mapX,
// mapY) and buffer cell (bufX, bufY) on, a step of (dx, dy) apart: for
// each, what RFL_NewRowHorz and RFL_NewRowVert do for a tile, with the
// drawing done in one call. A row of 21 took about 26ms on an 8MHz
// 68000 one call at a time, most of it calls and lookups.
static void RFL_NewTiles(int mapX, int mapY, int bufX, int bufY, int dx, int dy, int n)
{
	const void *bg[RF_BUFFER_WIDTH_TILES], *fg[RF_BUFFER_WIDTH_TILES];
	uint16_t backs[RF_BUFFER_WIDTH_TILES], fores[RF_BUFFER_WIDTH_TILES];

	// The map tiles, straight from the planes when the run is on the
	// map, which it is unless the view is at the very edge.
	int lastX = mapX + (n - 1) * dx, lastY = mapY + (n - 1) * dy;
	if (mapX >= 0 && mapY >= 0 && lastX < ca_mapWidth && lastY < ca_mapHeight)
	{
		uint32_t off = (uint32_t)((uint16_t)mapY * ca_mapWidth) + (uint16_t)mapX;
		int step = dy ? ca_mapWidth : 1;
		const uint16_t *p0 = CA_mapPlanes[0] + off, *p1 = CA_mapPlanes[1] + off;
		for (int i = 0; i < n; ++i, p0 += step, p1 += step)
		{
			backs[i] = *p0;
			fores[i] = *p1;
		}
	}
	else
	{
		for (int i = 0; i < n; ++i)
		{
			backs[i] = CA_TileAtPos(mapX + i * dx, mapY + i * dy, 0);
			fores[i] = CA_TileAtPos(mapX + i * dx, mapY + i * dy, 1);
		}
	}

	// RFL_CheckForAnimTile does nothing for a tile with no animation on
	// either plane, so only the others go to it (with any off the end of
	// the tileinfo, so that it warns as it would have).
	uint16_t nBack = ca_gfxInfoE.numTiles16, nFore = ca_gfxInfoE.numTiles16m;
	const uint8_t *backAnim = ti_tileInfo + nBack;
	const uint8_t *foreAnim = ti_tileInfo + nBack * 2 + nFore * 4;
	// RFL_MarkBlockDirty(x, y, 1, -1) for each, stepping the offset: the
	// cells are all in the buffer, and the offset is linear in them,
	// wrapping at the buffer's size.
	int pages = VL_GetNumBuffers();
	int offset = RFL_DirtyOffset(bufX, bufY);
	int offsetStep = dx + dy * RF_BUFFER_WIDTH_TILES;
	bool cached = true;
	for (int i = 0; i < n; ++i)
	{
		uint16_t back = backs[i], fore = fores[i];
		if (back > nBack || backAnim[back] || fore > nFore || foreAnim[fore])
			RFL_CheckForAnimTile(mapX + i * dx, mapY + i * dy);

		for (int page = 0; page < pages; ++page)
		{
			if (!rf_dirtyBlocks[page][offset])
				RFL_PushDirty(page, offset);
			rf_dirtyBlocks[page][offset] = 1;
		}
		offset += offsetStep;
		if (offset >= RF_BUFFER_SIZE)
			offset -= RF_BUFFER_SIZE;

		// A chunk not in the cache (an empty tile, say) sends the whole
		// run the old way: caching one could move the others.
		unsigned bc = (unsigned)(ca_gfxInfoE.offTiles16 + back);
		unsigned fc = (unsigned)(ca_gfxInfoE.offTiles16m + fore);
		bg[i] = bc < CA_MAX_GRAPH_CHUNKS ? ca_graphChunks[bc] : NULL;
		fg[i] = (fore && fc < CA_MAX_GRAPH_CHUNKS) ? ca_graphChunks[fc] : NULL;
		if (!bg[i] || (fore && !fg[i]))
			cached = false;
	}
	if (cached)
	{
		if (!rf_compositesReady)
		{
			// No pair has key 0xFFFFFFFF: fore 0 is never composited.
			memset(rf_compositeKey, 0xFF, sizeof(rf_compositeKey));
			memset(rf_compositeRun, 0, sizeof(rf_compositeRun));
			rf_runId = 0;
			rf_compositesReady = true;
		}
		// Runs are numbered from 1: a slot noted 0 belongs to none. A
		// slot last used 65,535 runs ago can look like this run's once
		// the numbers wrap, which only sends a tile to scratch.
		if (++rf_runId == 0)
			rf_runId = 1;
		for (int i = 0; i < n; ++i)
		{
			if (fg[i])
			{
				bg[i] = RFL_Composite(i, backs[i], fores[i], bg[i], fg[i]);
				fg[i] = NULL;
			}
		}
		VL_STDL_TileRun(rf_tileBuffer, bufX * 16, bufY * 16, dx * 16, dy * 16, bg, fg, n);
		return;
	}
	for (int i = 0; i < n; ++i)
	{
		RF_RenderTile16(bufX + i * dx, bufY + i * dy, backs[i]);
		RF_RenderTile16m(bufX + i * dx, bufY + i * dy, fores[i]);
	}
}
#endif

// Renders a new horizontal row.
// dir: true = bottom, false = top
void RFL_NewRowHorz(bool dir)
{
	int bufferRow;
	int mapRow;
	if (dir)
	{
		bufferRow = RF_BUFFER_HEIGHT_TILES - 1;
	}
	else
	{
		bufferRow = 0;
	}
	mapRow = RF_UnitToTile(rf_scrollYUnit) + bufferRow;
	int xOffset = RF_UnitToTile(rf_scrollXUnit);

#ifdef VL_STDL
	RFL_NewTiles(xOffset, mapRow, 0, bufferRow, 1, 0, RF_BUFFER_WIDTH_TILES);
#else
	// Add tiles to onscreen animation list
	for (int i = 0; i < RF_BUFFER_WIDTH_TILES; ++i)
	{
		RFL_CheckForAnimTile(i + xOffset, mapRow);
		RFL_MarkBlockDirty(i, bufferRow, 1, -1);
		RF_RenderTile16(i, bufferRow, CA_TileAtPos(xOffset + i, mapRow, 0));
		RF_RenderTile16m(i, bufferRow, CA_TileAtPos(xOffset + i, mapRow, 1));
	}
#endif
}

// Renders a new vertical row.
// dir: true = right, false = left
void RFL_NewRowVert(bool dir)
{
	int bufferCol;
	int mapCol;
	if (dir)
	{
		bufferCol = RF_BUFFER_WIDTH_TILES - 1;
	}
	else
	{
		bufferCol = 0;
	}
	mapCol = RF_UnitToTile(rf_scrollXUnit) + bufferCol;
	int yOffset = RF_UnitToTile(rf_scrollYUnit);

#ifdef VL_STDL
	RFL_NewTiles(mapCol, yOffset, bufferCol, 0, 0, 1, RF_BUFFER_HEIGHT_TILES);
#else
	// Check for animated tiles
	for (int i = 0; i < RF_BUFFER_HEIGHT_TILES; ++i)
	{
		RFL_CheckForAnimTile(mapCol, i + yOffset);
		RFL_MarkBlockDirty(bufferCol, i, 1, -1);
		RF_RenderTile16(bufferCol, i, CA_TileAtPos(mapCol, yOffset + i, 0));
		RF_RenderTile16m(bufferCol, i, CA_TileAtPos(mapCol, yOffset + i, 1));
	}
#endif
}

void RF_RepositionLimit(int scrollXunit, int scrollYunit)
{
	rf_scrollXUnit = scrollXunit;
	rf_scrollYUnit = scrollYunit;

	// Keep us within the map bounds.
	if (scrollXunit < rf_scrollXMinUnit)
		rf_scrollXUnit = rf_scrollXMinUnit;
	if (scrollYunit < rf_scrollYMinUnit)
		rf_scrollYUnit = rf_scrollYMinUnit;
	if (scrollXunit > rf_scrollXMaxUnit)
		rf_scrollXUnit = rf_scrollXMaxUnit;
	if (scrollYunit > rf_scrollYMaxUnit)
		rf_scrollYUnit = rf_scrollYMaxUnit;

	int scrollXtile = RF_UnitToTile(rf_scrollXUnit);
	int scrollYtile = RF_UnitToTile(rf_scrollYUnit);

	int leftHalf = (RF_SCREEN_WIDTH_TILES / 2);
	int topHalf = (RF_SCREEN_HEIGHT_TILES / 2);

	// Loop through the horizontal scroll blocks.
	for (int scrollBlockID = 0; scrollBlockID < rf_numHorzScrollBlocks; ++scrollBlockID)
	{
		// If one is in the left half of the screen...
		if (rf_horzScrollBlocks[scrollBlockID] >= scrollXtile &&
			scrollXtile + leftHalf >= rf_horzScrollBlocks[scrollBlockID])
		{
			// reposition ourselves to be to its right.
			rf_scrollXUnit = RF_TileToUnit(rf_horzScrollBlocks[scrollBlockID]) + RF_TileToUnit(1);
			break;
		}

		// If one is in the right half of the screen...
		if (scrollXtile + leftHalf + 1 <= rf_horzScrollBlocks[scrollBlockID] &&
			scrollXtile + RF_SCREEN_WIDTH_TILES >= rf_horzScrollBlocks[scrollBlockID])
		{
			// reposition ourselved to be at its left.
			rf_scrollXUnit = RF_TileToUnit(rf_horzScrollBlocks[scrollBlockID]) - RF_TileToUnit(RF_SCREEN_WIDTH_TILES);
			break;
		}
	}

	// Loop through the vertical scroll blocks.
	for (int scrollBlockID = 0; scrollBlockID < rf_numVertScrollBlocks; ++scrollBlockID)
	{
		// If one is in the top half of the screen...
		if (rf_vertScrollBlocks[scrollBlockID] >= scrollYtile &&
			scrollYtile + topHalf >= rf_vertScrollBlocks[scrollBlockID])
		{
			// reposition ourselves to be beneath it.
			rf_scrollYUnit = RF_TileToUnit(rf_vertScrollBlocks[scrollBlockID]) + RF_TileToUnit(1);
			break;
		}

		// If one is in the bottom half of the screen...
		if (scrollYtile + topHalf + 1 <= rf_vertScrollBlocks[scrollBlockID] &&
			scrollYtile + RF_SCREEN_HEIGHT_TILES >= rf_vertScrollBlocks[scrollBlockID])
		{
			// reposition ourselves to be above it.
			rf_scrollYUnit = RF_TileToUnit(rf_vertScrollBlocks[scrollBlockID]) - RF_TileToUnit(RF_SCREEN_HEIGHT_TILES);
			break;
		}
	}
}

void RFL_SmoothScrollLimit(int scrollXdelta, int scrollYdelta)
{
	rf_scrollXUnit += scrollXdelta;
	rf_scrollYUnit += scrollYdelta;

	int scrollXtile = RF_UnitToTile(rf_scrollXUnit);
	int scrollYtile = RF_UnitToTile(rf_scrollYUnit);

	if (scrollXdelta > 0)
	{
		scrollXtile += RF_SCREEN_WIDTH_TILES;
		for (int sb = 0; sb < rf_numHorzScrollBlocks; ++sb)
		{
			if (rf_horzScrollBlocks[sb] == scrollXtile)
			{
				rf_scrollXUnit &= ~0xff;
				break;
			}
		}
	}
	else if (scrollXdelta < 0)
	{
		for (int sb = 0; sb < rf_numHorzScrollBlocks; ++sb)
		{
			if (rf_horzScrollBlocks[sb] == scrollXtile)
			{
				rf_scrollXUnit &= ~0xff;
				rf_scrollXUnit += 256;
				break;
			}
		}
	}

	if (scrollYdelta > 0)
	{
		scrollYtile += RF_SCREEN_HEIGHT_TILES;
		for (int sb = 0; sb < rf_numVertScrollBlocks; ++sb)
		{
			if (rf_vertScrollBlocks[sb] == scrollYtile)
			{
				rf_scrollYUnit &= ~0xff;
				break;
			}
		}
	}
	else if (scrollYdelta < 0)
	{
		for (int sb = 0; sb < rf_numVertScrollBlocks; ++sb)
		{
			if (rf_vertScrollBlocks[sb] == scrollYtile)
			{
				rf_scrollYUnit &= ~0xff;
				rf_scrollYUnit += 256;
				break;
			}
		}
	}
}

void RFL_CalcTics()
{
	uint32_t inctime;
	if ((uint32_t)SD_GetLastTimeCount() > SD_GetTimeCount())
		SD_SetTimeCount(SD_GetLastTimeCount());

	if (in_demoState != IN_Demo_Off)
	{
		// If we're recording or playing a demo, we need the speed to be deterministic.
		uint32_t new_time = SD_GetLastTimeCount();
		while (new_time + (rf_demoTics * 2) > SD_GetTimeCount())
		{
#ifdef CK_STDL_PROFILE
			if (rf_demoFree)
				break;
#endif
#ifdef VL_STDL
			// The pacer has held the frame for that long already.
			if (VL_STDL_PaceCoversDemo())
				break;
#endif
			// As long as this takes no more than 10ms...
			SD_WaitTick();
		}
		// We do not want to lose demo sync
		SD_SetLastTimeCount(new_time + rf_demoTics);
		SD_SetTimeCount(new_time + (rf_demoTics * 2));
		SD_SetSpriteSync(rf_demoTics);
		return;
	}
	do
	{
		inctime = SD_GetTimeCount();
		SD_SetSpriteSync((uint16_t)(inctime & 0xFFFF) - (uint16_t)(SD_GetLastTimeCount() & 0xFFFF));

		// Ensure speed doesn't go too high. (We don't permit 0 or 1 tics).
		if (SD_GetSpriteSync() >= rf_minTics)
			break;
		// As long as this takes no more than 10ms...
		SD_WaitTick();
	} while (1);
	SD_SetLastTimeCount(inctime);

	// If the game is running at under 14 Hz, slow down gameplay rather than dropping too many frames.
	// (Which could cause the physics to be pretty broken.)
	if (SD_GetSpriteSync() > rf_maxTics)
	{
		SD_SetTimeCount(SD_GetTimeCount() - (SD_GetSpriteSync() - rf_maxTics));
		SD_SetSpriteSync(rf_maxTics);
	}
#ifdef VL_STDL
	// Frames are paced to a whole number of VBLs, which is not a whole
	// number of tics: the pacer gives the same step for each instead.
	{
		int even = VL_STDL_PaceTics();
		if (even)
			SD_SetSpriteSync(even > rf_maxTics ? rf_maxTics : even);
	}
#endif
}

void RF_Reposition(int scrollXunit, int scrollYunit)
{
	//TODO: Implement scrolling properly
	//NOTE: This should work now.
	RFL_RemoveAnimRect(RF_UnitToTile(rf_scrollXUnit), RF_UnitToTile(rf_scrollYUnit), RF_BUFFER_WIDTH_TILES, RF_BUFFER_HEIGHT_TILES);
	RF_RepositionLimit(scrollXunit, scrollYunit);
	int scrollXtile = RF_UnitToTile(rf_scrollXUnit);
	int scrollYtile = RF_UnitToTile(rf_scrollYUnit);

#ifdef VL_STDL
	// Everything is about to be redrawn, so the buffers can start from
	// wherever leaves the most room for the scrolling to come.
	{
		int above = scrollYtile - RF_UnitToTile(rf_scrollYMinUnit);
		int below = RF_UnitToTile(rf_scrollYMaxUnit) - scrollYtile;
		int left = scrollXtile - RF_UnitToTile(rf_scrollXMinUnit);
		int right = RF_UnitToTile(rf_scrollXMaxUnit) - scrollXtile;
		VL_STDL_PlaceForScroll(rf_tileBuffer, above, below, left, right);
		VL_STDL_PlaceForScroll(vl_emuegavgaadapter.screen, above, below, left, right);
	}
#endif

	RFL_SetupOnscreenAnimList();

	for (int ty = 0; ty < RF_BUFFER_HEIGHT_TILES; ++ty)
	{
		for (int tx = 0; tx < RF_BUFFER_WIDTH_TILES; ++tx)
		{
			RFL_CheckForAnimTile(tx + scrollXtile, ty + scrollYtile);
			RF_RenderTile16(tx, ty, CA_TileAtPos(tx + scrollXtile, ty + scrollYtile, 0));
			RF_RenderTile16m(tx, ty, CA_TileAtPos(tx + scrollXtile, ty + scrollYtile, 1));
			RFL_MarkBlockDirty(tx, ty, 1, -1);
		}
	}
}

void RF_SmoothScroll(int scrollXdelta, int scrollYdelta)
{
	int oldScrollXTile = RF_UnitToTile(rf_scrollXUnit), oldScrollYTile = RF_UnitToTile(rf_scrollYUnit);
	RFL_SmoothScrollLimit(scrollXdelta, scrollYdelta);
	int scrollXTileDelta = RF_UnitToTile(rf_scrollXUnit) - oldScrollXTile;
	int scrollYTileDelta = RF_UnitToTile(rf_scrollYUnit) - oldScrollYTile;

	// If we're not moving to a new tile at all, we can quit now.
	if (scrollXTileDelta == 0 && scrollYTileDelta == 0)
		return;

	if (scrollXTileDelta > 1 || scrollXTileDelta < -1 || scrollYTileDelta > 1 || scrollYTileDelta < -1)
	{
		// We redraw the whole thing if we move too much.
		RF_PH(6);
		RF_Reposition(rf_scrollXUnit, rf_scrollYUnit);
		RF_PH(10);
		return;
	}

	int dest_x = (scrollXTileDelta < 0) ? 16 : 0;
	int dest_y = (scrollYTileDelta < 0) ? 16 : 0;

	int src_x = (scrollXTileDelta > 0) ? 16 : 0;
	int src_y = (scrollYTileDelta > 0) ? 16 : 0;

	int wOffset = (scrollXTileDelta) ? -16 : 0;
	int hOffset = (scrollYTileDelta) ? -16 : 0;

	RF_PH(6);
	VL_SurfaceToSelf(rf_tileBuffer, dest_x, dest_y, src_x, src_y, RF_BUFFER_WIDTH_PIXELS + wOffset, RF_BUFFER_HEIGHT_PIXELS + hOffset);
	VL_ScrollScreen(scrollXTileDelta * 16, scrollYTileDelta * 16);

	// Scroll the dirty block buffer. Normalised to [0, RF_BUFFER_SIZE)
	// here, once per scroll step, so that every lookup can wrap with a
	// subtract instead of a division. Only the offset modulo the buffer
	// size was ever meaningful, so this changes no results.
	// The delta is a few tiles at most, so normalising needs a compare,
	// not the 68000's magic-multiply sequence for a modulo by 294.
	rf_dirtyBufferOffset += scrollXTileDelta + scrollYTileDelta * RF_BUFFER_WIDTH_TILES;
	while (rf_dirtyBufferOffset >= RF_BUFFER_SIZE)
		rf_dirtyBufferOffset -= RF_BUFFER_SIZE;
	while (rf_dirtyBufferOffset < 0)
		rf_dirtyBufferOffset += RF_BUFFER_SIZE;

	if (scrollXTileDelta)
	{
		RFL_NewRowVert((scrollXTileDelta > 0));
		if (scrollXTileDelta > 0)
		{
			RFL_RemoveAnimCol(RF_UnitToTile(rf_scrollXUnit) - 1);
		}
		else
		{
			RFL_RemoveAnimCol(RF_UnitToTile(rf_scrollXUnit) + RF_BUFFER_WIDTH_TILES);
		}
	}

	if (scrollYTileDelta)
	{
		RFL_NewRowHorz((scrollYTileDelta > 0));
		if (scrollYTileDelta > 0)
		{
			RFL_RemoveAnimRow(RF_UnitToTile(rf_scrollYUnit) - 1);
		}
		else
		{
			RFL_RemoveAnimRow(RF_UnitToTile(rf_scrollYUnit) + RF_BUFFER_HEIGHT_TILES);
		}
	}
	RF_PH(10);
}

void RF_PlaceEraser(int pxX, int pxY, int pxW, int pxH, int page)
{
#ifndef ALWAYS_REDRAW
	int arrayBase = RF_MAX_SPRITETABLEENTRIES * page;
	if (rf_freeSpriteEraserIndex[page] == RF_MAX_SPRITETABLEENTRIES)
		Quit("Too many sprite erasers.");
	int newIndex = rf_freeSpriteEraserIndex[page] + arrayBase;
	rf_spriteErasers[newIndex].pxX = pxX;
	rf_spriteErasers[newIndex].pxY = pxY;
	rf_spriteErasers[newIndex].pxW = pxW;
	rf_spriteErasers[newIndex].pxH = pxH;
	rf_freeSpriteEraserIndex[page]++;
#endif
}

void RF_EraseRegion(int pxX, int pxY, int pxW, int pxH)
{
	for (int page = 0; page < VL_GetNumBuffers(); ++page)
		RF_PlaceEraser(pxX, pxY, pxW, pxH, page);
}

int RF_GetLastPage(int page)
{
	// Called a few times per sprite per frame. The modulo was by a value
	// the compiler cannot see is 2, so it became a __modsi3 library call
	// on the 68000, and the two backend reads are indirect calls. The
	// result is always within one buffer count, so a subtract does it.
	int pages = VL_GetNumBuffers();
	int last = VL_GetActiveBuffer() - page + pages;
	if (last >= pages)
		last -= pages;
	return last;
}

void RF_RemoveSpriteDraw(RF_SpriteDrawEntry **drawEntry)
{
	if (!drawEntry)
		return;
	if (!(*drawEntry))
		return;

	rf_numSpriteDraws--;
#if 0
	if (rf_firstSpriteTableEntry[(*drawEntry)->zLayer] == (*drawEntry))
	{
		(*drawEntry)->prev = 0;
		rf_firstSpriteTableEntry[(*drawEntry)->zLayer] = (*drawEntry)->next;
	}

	if ((*drawEntry)->prev)
		(*drawEntry)->prev->next = (*drawEntry)->next;

#endif
	if ((*drawEntry)->updateCount < VL_GetNumBuffers())
	{
		if (!(*drawEntry)->updateCount)
			RF_PlaceEraser((*drawEntry)->x, (*drawEntry)->y, (*drawEntry)->sw, (*drawEntry)->sh, RF_GetLastPage(0));
		RF_PlaceEraser((*drawEntry)->x, (*drawEntry)->y, (*drawEntry)->sw, (*drawEntry)->sh, RF_GetLastPage(1));
	}

	if ((*drawEntry)->next)
		(*drawEntry)->next->prevNextPtr = (*drawEntry)->prevNextPtr;

	(*((*drawEntry)->prevNextPtr)) = (*drawEntry)->next;
	(*drawEntry)->next = rf_freeSpriteTableEntry;
	rf_freeSpriteTableEntry = *drawEntry;
	(*drawEntry)->opaqueW = 0;
	if (rf_opaqueSprite == *drawEntry)
		rf_opaqueSprite = 0;
	*drawEntry = 0;
}

// Restores a rectangle of the page being drawn on from the tile buffer
// (buffer pixels, already inside the buffer), and marks its tiles for
// the sprites over them to be drawn again.
static void RFL_EraseRect(int pxX, int pxY, int pxW, int pxH, int activeBuffer, uint8_t *dirty)
{
	if (pxW < 1 || pxH < 1)
		return;
	{
		// Widen the restore to whole 16-pixel groups. Source and
		// destination are the same coordinates in the tile buffer
		// and the page, so the extra pixels are painted with the
		// background that already belongs there, and every sprite
		// for this frame is drawn after all the erasers run. That
		// makes it a group-aligned copy, which the backend does
		// directly instead of through the general clipped blitter.
		int ex = pxX & ~15;
		int ew = ((pxX + pxW + 15) & ~15) - ex;
		if (ex + ew > RF_BUFFER_WIDTH_PIXELS)
			ew = RF_BUFFER_WIDTH_PIXELS - ex;
		VL_SurfaceToScreen(rf_tileBuffer, ex, pxY, ex, pxY, ew, pxH);
	}

	// Mark the affected tiles dirty with '2', to force sprites to
	// redraw.
	int tileX1 = RF_PixelToTile(pxX);
	int tileY1 = RF_PixelToTile(pxY);
	int tileX2 = RF_PixelToTile(pxX + pxW - 1);
	int tileY2 = RF_PixelToTile(pxY + pxH - 1);
	if (tileX2 > RF_BUFFER_WIDTH_TILES - 1)
		tileX2 = RF_BUFFER_WIDTH_TILES - 1;
	if (tileY2 > RF_BUFFER_HEIGHT_TILES - 1)
		tileY2 = RF_BUFFER_HEIGHT_TILES - 1;
	for (int ty = tileY1; ty <= tileY2; ++ty)
	{
		int o = RFL_DirtyOffset(tileX1, ty);
		for (int tx = tileX1; tx <= tileX2; ++tx)
		{
			if (!dirty[o])
				RFL_PushDirty(activeBuffer, o);
			dirty[o] = 2;
			if (++o >= RF_BUFFER_SIZE)
				o = 0;
		}
	}
}

void RFL_ProcessSpriteErasers()
{
	int activeBuffer = VL_GetActiveBuffer();
#ifndef ALWAYS_REDRAW
	int arrayBase = RF_MAX_SPRITETABLEENTRIES * activeBuffer;
	int eraserEnd = arrayBase + rf_freeSpriteEraserIndex[activeBuffer];
	uint8_t *dirty = rf_dirtyBlocks[activeBuffer];
	int scrollPxX = RF_UnitToTile(rf_scrollXUnit) * 16;
	int scrollPxY = RF_UnitToTile(rf_scrollYUnit) * 16;

	// The solid block's rectangle in the buffer, if there is one. It is
	// on this page where it now is, or will be drawn there this frame
	// (it has updates owing), over everything: what an eraser would put
	// back under it is never seen. So erasers go round it. The tiles
	// they do restore are still marked, and the block is drawn again if
	// any are its own: an eraser's edge is widened to whole groups, which
	// can take a few pixels off the block's side.
	int ox1 = 0, oy1 = 0, ox2 = 0, oy2 = 0;
	if (rf_opaqueSprite && rf_opaqueSprite->opaqueW > 0)
	{
		ox1 = rf_opaqueSprite->x + rf_opaqueSprite->opaqueX - scrollPxX;
		oy1 = rf_opaqueSprite->y - scrollPxY;
		ox2 = ox1 + rf_opaqueSprite->opaqueW;
		oy2 = oy1 + rf_opaqueSprite->sh;
		if (ox1 < 0)
			ox1 = 0;
		if (oy1 < 0)
			oy1 = 0;
		if (ox2 > RF_BUFFER_WIDTH_PIXELS)
			ox2 = RF_BUFFER_WIDTH_PIXELS;
		if (oy2 > RF_BUFFER_HEIGHT_PIXELS)
			oy2 = RF_BUFFER_HEIGHT_PIXELS;
	}
	bool opaque = ox2 > ox1 && oy2 > oy1;

	for (int i = arrayBase; i < eraserEnd; ++i)
	{
		rf_spriteErasers[i].pxX -= scrollPxX;
		rf_spriteErasers[i].pxY -= scrollPxY;

		if (rf_spriteErasers[i].pxX < 0)
		{
			rf_spriteErasers[i].pxW += rf_spriteErasers[i].pxX;
			rf_spriteErasers[i].pxX = 0;
		}
		if (rf_spriteErasers[i].pxY < 0)
		{
			rf_spriteErasers[i].pxH += rf_spriteErasers[i].pxY;
			rf_spriteErasers[i].pxY = 0;
		}
		int x2 = rf_spriteErasers[i].pxX + rf_spriteErasers[i].pxW;
		int y2 = rf_spriteErasers[i].pxY + rf_spriteErasers[i].pxH;
		if (x2 > RF_BUFFER_WIDTH_PIXELS)
		{
			rf_spriteErasers[i].pxW = RF_BUFFER_WIDTH_PIXELS - rf_spriteErasers[i].pxX;
			x2 = rf_spriteErasers[i].pxX + rf_spriteErasers[i].pxW;
		}
		if (y2 > RF_BUFFER_HEIGHT_PIXELS)
		{
			rf_spriteErasers[i].pxH = RF_BUFFER_HEIGHT_PIXELS - rf_spriteErasers[i].pxY;
			y2 = rf_spriteErasers[i].pxY + rf_spriteErasers[i].pxH;
		}

		// Only process if on-screen.
		if (rf_spriteErasers[i].pxW < 1 || rf_spriteErasers[i].pxH < 1)
			continue;

		int x1 = rf_spriteErasers[i].pxX, y1 = rf_spriteErasers[i].pxY;
		if (opaque && x1 < ox2 && x2 > ox1 && y1 < oy2 && y2 > oy1)
		{
			// What is above the block, below it, and either side of it.
			RFL_EraseRect(x1, y1, x2 - x1, oy1 - y1, activeBuffer, dirty);
			RFL_EraseRect(x1, oy2, x2 - x1, y2 - oy2, activeBuffer, dirty);
			int my1 = y1 > oy1 ? y1 : oy1, my2 = y2 < oy2 ? y2 : oy2;
			RFL_EraseRect(x1, my1, ox1 - x1, my2 - my1, activeBuffer, dirty);
			RFL_EraseRect(ox2, my1, x2 - ox2, my2 - my1, activeBuffer, dirty);
			continue;
		}
		RFL_EraseRect(x1, y1, x2 - x1, y2 - y1, activeBuffer, dirty);
	}
#endif
	//Reset
	rf_freeSpriteEraserIndex[activeBuffer] = 0;
}

void RF_SetSpriteOpaque(RF_SpriteDrawEntry *drawEntry, int x, int w)
{
	if (!drawEntry)
		return;
	if (rf_opaqueSprite && rf_opaqueSprite != drawEntry)
		rf_opaqueSprite->opaqueW = 0;
	// The art is drawn shift * 2 pixels into the sprite's rectangle.
	drawEntry->opaqueX = drawEntry->shift * 2 + x;
	drawEntry->opaqueW = w;
	rf_opaqueSprite = drawEntry;
}

void RF_AddSpriteDraw(RF_SpriteDrawEntry **drawEntry, int unitX, int unitY, int chunk, bool allWhite, int zLayer)
{
	bool insertNeeded = true;
	if (chunk == 0 || chunk == -1)
	{
		RF_RemoveSpriteDraw(drawEntry);
		return;
	}

	RF_SpriteDrawEntry *sde = *drawEntry;

	if (sde)
	{
		if (sde->updateCount < VL_GetNumBuffers())
		{
			if (!sde->updateCount)
				RF_PlaceEraser(sde->x, sde->y, sde->sw, sde->sh, RF_GetLastPage(0));
			RF_PlaceEraser(sde->x, sde->y, sde->sw, sde->sh, RF_GetLastPage(1));
		}

		//TODO: Support changing zLayers properly.
		if (zLayer == sde->zLayer)
		{
			insertNeeded = false;
		}
		else
		{
			if (sde->next)
			{
				sde->next->prevNextPtr = sde->prevNextPtr;
			}
			*(sde->prevNextPtr) = sde->next;
		}
	}
	else if (rf_freeSpriteTableEntry)
	{
		// Grab a new spritedraw pointer.
		sde = rf_freeSpriteTableEntry;
		rf_freeSpriteTableEntry = rf_freeSpriteTableEntry->next;
		rf_numSpriteDraws++;
	}
	else
	{
		Quit("RF_AddSpriteDraw: No free spots in spritearray");
	}

	// Add the SpriteDrawEntry to the table for its z-layer.

	if (insertNeeded)
	{
		if (rf_firstSpriteTableEntry[zLayer])
			rf_firstSpriteTableEntry[zLayer]->prevNextPtr = &sde->next;
		sde->next = rf_firstSpriteTableEntry[zLayer];
		rf_firstSpriteTableEntry[zLayer] = sde;
		sde->prevNextPtr = &rf_firstSpriteTableEntry[zLayer];
	}

	int sprite_number = chunk - ca_gfxInfoE.offSprites;

	if (!CA_GetGrChunk(ca_gfxInfoE.offSprites, sprite_number, "Sprite", false))
		Quit("RF_AddSpriteDraw: Placed an uncached sprite");

	VH_ShiftedSprite *shifted = VH_GetShiftedSprite(chunk);
	VH_SpriteTableEntry ste = VH_GetSpriteTableEntry(sprite_number);

	int unshiftedX = RF_UnitToPixel(unitX + ste.originX);
	// On the ST a sprite must land on a 16-pixel group or the blit takes
	// the slow half-group merge, so x is rounded to 16 and the sub-
	// position is covered by eight pre-shifts instead of four. Same set
	// of pixel positions either way.
#ifdef VL_STDL
	int shift = (unshiftedX & 15) / 2;
#else
	int shift = (unshiftedX&7) / 2;
#endif

	// If NOPAN is enabled, always use the unshifted sprite.
	if (vl_noPan)
		shift = 0;

	sde->chunk = chunk;
	sde->zLayer = zLayer;
#ifdef VL_STDL
	sde->x = unshiftedX & ~15;
#else
	sde->x = unshiftedX & ~7;
#endif
	sde->y = RF_UnitToPixel(unitY + ste.originY);
	sde->sw = VH_GetShiftedSpriteWidth(shifted, shift);
	sde->sh = ste.height;
	sde->maskOnly = allWhite;
	sde->updateCount = VL_GetNumBuffers();

	sde->shift = shift;
	// Its caller says so again if it is still a solid block.
	sde->opaqueW = 0;

	*drawEntry = sde;
}

RF_SpriteDrawEntry *RF_ConvertSpriteArray16BitOffsetToPtr(uint16_t drawEntryoffset)
{
	return drawEntryoffset ? &rf_spriteTable[(drawEntryoffset - CK_INT(ck_exe_spriteArrayOffset, 0x0000)) / 32] : NULL;
}

uint16_t RF_ConvertSpriteArrayPtrTo16BitOffset(RF_SpriteDrawEntry *drawEntry)
{
	return drawEntry ? ((drawEntry - rf_spriteTable) * 32 + CK_INT(ck_exe_spriteArrayOffset, 0x0000)) : 0;
}

void RF_RemoveSpriteDrawUsing16BitOffset(int16_t *drawEntryOffset)
{
	if (drawEntryOffset)
	{
		RF_SpriteDrawEntry *drawEntry = RF_ConvertSpriteArray16BitOffsetToPtr(*drawEntryOffset);
		RF_RemoveSpriteDraw(&drawEntry);
		*drawEntryOffset = 0;
	}
}

void RF_AddSpriteDrawUsing16BitOffset(int16_t *drawEntryOffset, int unitX, int unitY, int chunk, bool allWhite, int zLayer)
{
	RF_SpriteDrawEntry *drawEntry = RF_ConvertSpriteArray16BitOffsetToPtr(*drawEntryOffset);
	RF_AddSpriteDraw(&drawEntry, unitX, unitY, chunk, allWhite, zLayer);
	*drawEntryOffset = RF_ConvertSpriteArrayPtrTo16BitOffset(drawEntry);
}

void RFL_DrawSpriteList()
{
	int activeBuffer = VL_GetActiveBuffer();
	uint8_t *dirty = rf_dirtyBlocks[activeBuffer];
	for (int zLayer = 0; zLayer < RF_NUM_SPRITE_Z_LAYERS; ++zLayer)
	{
		// All but the final z layer (3) are below fore-foreground tiles.
		if (zLayer == 3)
		{
			RF_PH(3);
			RFL_RenderForeTiles();
			RF_PH(8);
		}

		for (RF_SpriteDrawEntry *sde = rf_firstSpriteTableEntry[zLayer]; sde; sde = sde->next)
		{
			int pixelX = sde->x - RF_UnitToTile(rf_scrollXUnit) * 16;
			int pixelY = sde->y - RF_UnitToTile(rf_scrollYUnit) * 16;
			int tileX1 = CK_Cross_max(RF_PixelToTile(pixelX), 0);
			int tileY1 = CK_Cross_max(RF_PixelToTile(pixelY), 0);
			int tileX2 = CK_Cross_min(RF_PixelToTile(pixelX + sde->sw), RF_BUFFER_WIDTH_TILES - 1);
			int tileY2 = CK_Cross_min(RF_PixelToTile(pixelY + sde->sh), RF_BUFFER_HEIGHT_TILES - 1);

			// Check the sprite is in-bounds.
			if (tileX2 < tileX1 || tileY2 < tileY1)
				continue;
#ifdef ALWAYS_REDRAW
			sde->updateCount = VL_GetNumBuffers();
#endif

			if (!sde->updateCount)
			{
				for (int y = tileY1; y <= tileY2; ++y)
				{
					int o = RFL_DirtyOffset(tileX1, y);
					for (int x = tileX1; x <= tileX2; ++x)
					{
						if (dirty[o])
						{
							sde->updateCount = 1;
							goto drawSprite;
						}
						if (++o >= RF_BUFFER_SIZE)
							o = 0;
					}
				}
			}

		drawSprite:
			if (sde->updateCount)
			{
				if (sde->maskOnly)
				{
					RF_PH(3);
					VH_DrawShiftedSpriteMask(pixelX, pixelY, sde->chunk, sde->shift, 15);
					RF_PH(9);
				}
				else
				{
					RF_PH(3);
					VH_DrawShiftedSprite(pixelX, pixelY, sde->chunk, sde->shift);
					RF_PH(9);
				}
				for (int y = tileY1; y <= tileY2; ++y)
				{
					int o = RFL_DirtyOffset(tileX1, y);
					for (int x = tileX1; x <= tileX2; ++x)
					{
						if (!dirty[o])
							RFL_PushDirty(activeBuffer, o);
						dirty[o] = 3;
						if (++o >= RF_BUFFER_SIZE)
							o = 0;
					}
				}
				sde->updateCount--;
			}
		}
	}
}

RF_SpriteDrawEntry *tmp = 0;

void RFL_UpdateTiles()
{
#ifndef ALWAYS_REDRAW
	// Walk the cells that were actually marked, not all 294.
	int page = VL_GetActiveBuffer();
	const uint8_t *dirty = rf_dirtyBlocks[page];
	int n = rf_dirtyCount[page];
#ifdef VL_STDL
	// Gathered, and copied in one call.
	uint8_t tx[RF_BUFFER_SIZE], ty[RF_BUFFER_SIZE];
	int m = 0;
#endif
	for (int i = 0; i < n; ++i)
	{
		int offset = rf_dirtyList[page][i];
		if (dirty[offset] == 1)
		{
			int cell = RFL_DirtyCell(offset);
			int x = rf_cellX[cell], y = rf_cellY[cell];
#ifdef CK_STDL_PROFILE
			rf_nTiles++;
#endif
#ifdef VL_STDL
			tx[m] = (uint8_t)x;
			ty[m] = (uint8_t)y;
			++m;
#else
			VL_SurfaceToScreen(rf_tileBuffer, x * 16, y * 16, x * 16, y * 16, 16, 16);
#endif
		}
	}
#ifdef VL_STDL
	VL_STDL_CopyTiles(rf_tileBuffer, vl_emuegavgaadapter.screen, tx, ty, m);
#endif
#endif
}

void RF_Refresh()
{
#ifdef VL_STDL
	VL_STDL_BeginDraw();
#endif
	RF_PH(6);
	RFL_AnimateTiles();
	RF_PH(0);

#ifdef ALWAYS_REDRAW
	VL_SurfaceToScreen(rf_tileBuffer, 0, 0, 0, 0, RF_BUFFER_WIDTH_PIXELS, RF_BUFFER_HEIGHT_PIXELS);
#endif

	//TODO: Work out how to do scrolling before using this
	RFL_UpdateTiles();
	RF_PH(1);
	RFL_ProcessSpriteErasers();
	RF_PH(2);

	RFL_DrawSpriteList();
	RF_PH(3);

	// No blocks should be dirty on this page after the frame has been
	// rendered. Marking every (x, y) clean touches every entry exactly
	// once - the offset map is a rotation, so it is a permutation of the
	// buffer - which makes this identical to clearing the page outright,
	// and saves 294 calls a frame.
	{
		int _pg = VL_GetActiveBuffer();
		memset(rf_dirtyBlocks[_pg], 0, RF_BUFFER_SIZE);
		rf_dirtyCount[_pg] = 0;
	}

	if (rf_drawFunc)
		rf_drawFunc();

	// 0xef for the X-direction to match EGA keen's 2px horz scrolling.
	VL_SetScrollCoords(RF_UnitToPixel(rf_scrollXUnit & 0xef), RF_UnitToPixel(rf_scrollYUnit & 0xff));
	RF_PH(4);
	VL_SwapOnNextPresent();
#ifdef VL_STDL
	if (in_demoState != IN_Demo_Off)
		VL_STDL_PaceFrame(rf_demoTics, true);
	else
		VL_STDL_PaceFrame(rf_minTics, false);
#endif
	VL_Present();
	RF_PH(5);
	RFL_CalcTics();
	RF_PH(7);
#ifdef CK_STDL_PROFILE
	{
		static uint32_t lastTiles;
		VL_STDL_FrameNote(SD_GetSpriteSync(), (int)(rf_nTiles - lastTiles), rf_fph);
		memset(rf_fph, 0, sizeof(rf_fph));
		lastTiles = rf_nTiles;
		if ((rf_phFrames & 63) == 63)
			lastTiles = 0;
	}
	// After the last phase, so the log write is not charged to a phase.
	if ((++rf_phFrames & 63) == 0)
	{
		CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "RFMS(64): tiles %lu erasers %lu sprdraw %lu foretiles %lu anim %lu present %lu calctics %lu logic %lu scroll %lu | sound %lu in %lu calls | ntiles %lu fast %lu slow %lu\n",
			(unsigned long)rf_ph[1], (unsigned long)rf_ph[2], (unsigned long)rf_ph[9], (unsigned long)rf_ph[8],
			(unsigned long)rf_ph[0], (unsigned long)rf_ph[5], (unsigned long)rf_ph[7], (unsigned long)rf_ph[6], (unsigned long)rf_ph[10],
			(unsigned long)sd_stdl_serviceMs, (unsigned long)(sd_stdl_serviceCalls / 64),
			(unsigned long)(rf_nTiles / 64),
			(unsigned long)(vl_stdl_fast / 64), (unsigned long)(vl_stdl_slow / 64));
		CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "PAGEHASH(64): %08lx\n", (unsigned long)VL_STDL_HashPages(vl_emuegavgaadapter.screen));
		// One-shot: what a name lookup costs, so the per-frame count above
		// can be turned into milliseconds.
		if (!rf_varsCalibrated)
		{
			rf_varsCalibrated = true;
			CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "VARS: %lu lookups/frame, 20000 lookups took %lu ms\n",
				(unsigned long)(ck_varLookups / 64), (unsigned long)CK_VAR_ProfileLookupLoop(20000));
		}
		else
		{
			CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "VARS: %lu lookups/frame\n",
				(unsigned long)(ck_varLookups / 64));
		}
		{
			static uint32_t mushDone;
			uint32_t n = sd_mushCount;
			if (n - mushDone > 32)
				mushDone = n - 32;
			for (; mushDone != n; ++mushDone)
				CK_Cross_LogMessage(CK_LOG_MSG_NORMAL, "MUSH size %ld block %ld hash %08lx\n",
					(long)sd_mush[mushDone % 32].size, (long)sd_mush[mushDone % 32].block, (unsigned long)sd_mush[mushDone % 32].hash);
		}
		ck_varLookups = 0;
		vl_stdl_fast = vl_stdl_slow = 0;
		sd_stdl_serviceMs = sd_stdl_serviceCalls = 0;
		rf_nTiles = 0;
		for (int _i = 0; _i < 11; _i++) rf_ph[_i] = 0;
		rf_phLast = STDL_GetTicks();
	}
#endif
}
