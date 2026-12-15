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

#ifndef CK_ACT_H
#define CK_ACT_H

#include <stdint.h>

typedef struct CK_object CK_object;
typedef struct CK_action CK_action;

typedef void (*CK_ACT_Function)(CK_object *obj);
typedef void (*CK_ACT_ColFunction)(CK_object *obj1, CK_object *obj2);

void CK_ACT_SetupFunctions();
void CK_ACT_AddFunction(const char *fnName, CK_ACT_Function fn);
void CK_ACT_AddColFunction(const char *fnName, CK_ACT_ColFunction fn);
CK_ACT_Function CK_ACT_GetFunction(const char *fnName);
CK_ACT_ColFunction CK_ACT_GetColFunction(const char *fnName);
void CK_VAR_Startup();
const char *CK_VAR_GetString(const char *name, const char *def);
intptr_t CK_VAR_GetInt(const char *name, intptr_t def);
intptr_t *CK_VAR_GetIntArray(const char *name);
intptr_t CK_VAR_GetIntArrayElement(const char *name, int index);
const char **CK_VAR_GetStringArray(const char *name);
const char *CK_VAR_GetStringArrayElement(const char *name, int index);
CK_action *CK_GetActionByName(const char *name);
CK_action *CK_GetOrCreateActionByName(const char *name);
CK_action *CK_LookupActionFrom16BitOffset(uint16_t offset); // POTENTIALLY SLOW function - Use in game loading only!
void CK_VAR_SetInt(const char *name, intptr_t val);
void CK_VAR_SetString(const char *name, const char *val);
void CK_VAR_LoadVars(const char *filename);

#ifdef CK_STRINGS_LINKED
// TODO: This is here in case we want to support building string values directly
// into the executable again. (I have an in-progress tool to do this, though
// it lacks support for a few things, so it's not workable at present.)
#define CK_STRING(s) STRING_ ## s
#else
#define CK_STRING(s) CK_VAR_GetString(#s, #s)
#endif

#ifdef CK_VARS_LINKED
#define CK_INT(name, def) INT_ ## name
#define CK_CHUNKNUM(name) INT_ ## name
#define CK_SOUNDNUM(name) INT_ ## name
#define CK_ACTION(name) (&name)
#define CK_FUNCTION(name) (&name)
typedef int16_t chunk_id_t;
#define CK_CHUNKID(name) CK_CHUNKNUM(name)
#define CK_LookupChunk(id) (id)
#define CK_INTARRAY(name) INTARRAY_ ## name
#define CK_INTELEMENT(name, i) (CK_INTARRAY(name)[i])
#define CK_STRINGARRAY(name) STRARRAY_ ## name
#define CK_STRINGELEMENT(name, i) (CK_STRINGARRAY(name)[i])
#define CK_FILENAME(name, def) STRINGS_ ## name
#elif defined(__GNUC__) && !defined(CK_VARS_UNCACHED)
// Each CK_INT/CK_ACTION/... site caches what its name resolved to, so
// the hash-and-strcmp lookup runs once, not on every frame. A plain
// 68000 spent about 9% of in-level time in those lookups (Hatari
// profile, Keen 4 demos, 2026-12-15). str_generation changes whenever
// any table gains an entry or is created, which invalidates every
// cache; variables are only ever set that way. An unset integer keeps
// its default unevaluated until it is used, so a default that depends
// on run-time state (ck6_misc.c's -color) still comes out right.
typedef struct CK_VAR_Cache
{
	// str_generation when filled; with the top bit set for a name that
	// is not set, which then never matches the fast test below.
	uint32_t gen;
	intptr_t val;
} CK_VAR_Cache;
extern uint32_t str_generation;
intptr_t CK_VAR_CachedInt(CK_VAR_Cache *c, const char *name, intptr_t def);
intptr_t CK_VAR_CachedAction(CK_VAR_Cache *c, const char *name);
intptr_t CK_VAR_CachedFunction(CK_VAR_Cache *c, const char *name);
intptr_t CK_VAR_CachedIntArray(CK_VAR_Cache *c, const char *name);
// The out-of-line slow paths keep each site to a compare and a load:
// inlining the fill grew the program by 73KB.
#define CK_VAR_CACHED(type, kind, name) ({ \
	static CK_VAR_Cache ck_varCache_; \
	(type)(ck_varCache_.gen == str_generation ? ck_varCache_.val : CK_VAR_Cached##kind(&ck_varCache_, #name)); })
#define CK_INT(name, default) ({ \
	static CK_VAR_Cache ck_varCache_; \
	ck_varCache_.gen == str_generation ? ck_varCache_.val : CK_VAR_CachedInt(&ck_varCache_, #name, (intptr_t)(default)); })
#define CK_CHUNKNUM(name) CK_INT(name, 0)
#define CK_SOUNDNUM(name) CK_INT(name, 0)
#define CK_ACTION(name) CK_VAR_CACHED(CK_action *, Action, name)
#define CK_FUNCTION(name) CK_VAR_CACHED(CK_ACT_Function, Function, name)
typedef const char *chunk_id_t;
#define CK_CHUNKID(name) #name
#define CK_LookupChunk(id) CK_VAR_GetInt(id, 0)
#define CK_INTARRAY(name) CK_VAR_CACHED(intptr_t *, IntArray, name)
#define CK_INTELEMENT(name, i) CK_VAR_GetIntArrayElement(#name, i)
#define CK_STRINGARRAY(name) CK_VAR_GetStringArray(#name)
#define CK_STRINGELEMENT(name, i) CK_VAR_GetStringArrayElement(#name, i)
#define CK_FILENAME(name, def) CK_VAR_GetString(#name, FS_AdjustExtension(def))
#else
#define CK_INT(name, default) CK_VAR_GetInt(#name, default)
#define CK_CHUNKNUM(name) CK_VAR_GetInt(#name, 0)
#define CK_SOUNDNUM(name) CK_VAR_GetInt(#name, 0)
#define CK_ACTION(name) CK_GetActionByName(#name)
#define CK_FUNCTION(name) CK_ACT_GetFunction(#name)
typedef const char *chunk_id_t;
#define CK_CHUNKID(name) #name
#define CK_LookupChunk(id) CK_VAR_GetInt(id, 0)
#define CK_INTARRAY(name) CK_VAR_GetIntArray(#name)
#define CK_INTELEMENT(name, i) CK_VAR_GetIntArrayElement(#name, i)
#define CK_STRINGARRAY(name) CK_VAR_GetStringArray(#name)
#define CK_STRINGELEMENT(name, i) CK_VAR_GetStringArrayElement(#name, i)
#define CK_FILENAME(name, def) CK_VAR_GetString(#name, FS_AdjustExtension(def))
#endif


#endif

