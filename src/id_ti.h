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

#ifndef ID_TI_H
#define ID_TI_H

#include <stdint.h>

#include "id_ca.h"

// Tileinfo lookups. These run for every tile a scroll brings on screen,
// every foreground tile a sprite crosses and every clip test, hundreds
// of times a frame; out of line, the call cost the 68000 more than the
// lookup. Out-of-range tiles read as 0, and warn, as they always have.

extern uint8_t *ti_tileInfo;

// Logs an out-of-bounds access (where CK_WARN_ON_TILEINFO_OOB is set).
void TI_WarnOutOfBounds(const char *function, uint16_t tile);

#define TI_LOOKUP(type, name, limit, base) \
	static inline type name(uint16_t tile) \
	{ \
		const int index = tile + (base); \
		if (tile > (limit)) \
		{ \
			TI_WarnOutOfBounds(#name, tile); \
			return 0; \
		} \
		return (type)ti_tileInfo[index]; \
	}

TI_LOOKUP(uint8_t, TI_BackAnimTime, ca_gfxInfoE.numTiles16, 0)
TI_LOOKUP(int8_t, TI_BackAnimTile, ca_gfxInfoE.numTiles16, ca_gfxInfoE.numTiles16)
TI_LOOKUP(uint8_t, TI_ForeTop, ca_gfxInfoE.numTiles16m, ca_gfxInfoE.numTiles16 * 2)
TI_LOOKUP(uint8_t, TI_ForeRight, ca_gfxInfoE.numTiles16m, ca_gfxInfoE.numTiles16 * 2 + ca_gfxInfoE.numTiles16m)
TI_LOOKUP(uint8_t, TI_ForeBottom, ca_gfxInfoE.numTiles16m, ca_gfxInfoE.numTiles16 * 2 + ca_gfxInfoE.numTiles16m * 2)
TI_LOOKUP(uint8_t, TI_ForeLeft, ca_gfxInfoE.numTiles16m, ca_gfxInfoE.numTiles16 * 2 + ca_gfxInfoE.numTiles16m * 3)
TI_LOOKUP(int8_t, TI_ForeAnimTile, ca_gfxInfoE.numTiles16m, ca_gfxInfoE.numTiles16 * 2 + ca_gfxInfoE.numTiles16m * 4)
TI_LOOKUP(uint8_t, TI_ForeMisc, ca_gfxInfoE.numTiles16m, ca_gfxInfoE.numTiles16 * 2 + ca_gfxInfoE.numTiles16m * 5)
TI_LOOKUP(uint8_t, TI_ForeAnimTime, ca_gfxInfoE.numTiles16m, ca_gfxInfoE.numTiles16 * 2 + ca_gfxInfoE.numTiles16m * 6)

#undef TI_LOOKUP

#endif
