/*
Omnispeak: A Commander Keen Reimplementation
Atari ST video backend on STDL: hand-written 68000 inner loops
Copyright (C) 2026 Neil Rackett
SPDX-License-Identifier: GPL-2.0-or-later

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * _vl_stdl_plane_rows: writes one bit plane of row pairs, as the
 * Terminator intro's COMMANDER needs (id_vl_stdl.c,
 * VL_STDL_TermCommander). A row is a run of segments, each a run of
 * plane words 8 bytes apart; both rows of a pair get the same words.
 *
 *   void vl_stdl_plane_rows(uint8_t *dst, long stride,
 *                           const uint8_t *src, long srcStride,
 *                           long pairs, const VL_STDL_Seg *segs,
 *                           long nsegs);
 *
 * A segment is { entry, offset }: the code to run, from one of the
 * tables below, and where its words go relative to the row (the plane
 * word of the row's first group). Every segment reads its bytes from
 * where the last left off, starting at src for each pair.
 *
 * The runs are fully unrolled with fixed displacements; a segment of
 * n words enters its run n words before the end (Duff's device), so
 * offset is the address of the run's word 0, not the segment's: 8 *
 * (first word + n - VL_STDL_RUN) bytes from the row.
 *
 * 68000 cycles a word, both rows: zeros 24, a word-aligned source 32,
 * a byte-aligned one 64 (no faster way to join two bytes that
 * straddle a word). gcc's loops took 64 to 104 plus a call per
 * segment, which kept the intro to 15 frames a second.
 *
 * Registers in a run: a0 source bytes, a1 row 0, a2 row 1, d7 zero.
 */

#define RUN 22

	.text
	.even

	.globl	_vl_stdl_plane_rows
_vl_stdl_plane_rows:
	movem.l	%d2-%d7/%a2-%a6,-(%sp)
	move.l	48(%sp),%a4		/* dst */
	move.l	52(%sp),%d6		/* stride */
	move.l	56(%sp),%a5		/* src */
	move.l	60(%sp),%d5		/* srcStride */
	move.l	64(%sp),%d4		/* pairs */
	move.l	68(%sp),%d1		/* segs */
	move.l	72(%sp),%d3		/* nsegs */
	subq.l	#1,%d4
	bmi.s	9f
	subq.l	#1,%d3
	bmi.s	9f
	moveq	#0,%d7
1:	move.l	%a5,%a0
	move.l	%d1,%a3
	move.w	%d3,%d2
2:	move.l	(%a3)+,%a6
	move.l	%a4,%a1
	add.l	(%a3)+,%a1
	lea	0(%a1,%d6.l),%a2
	jsr	(%a6)
	dbf	%d2,2b
	add.l	%d6,%a4
	add.l	%d6,%a4
	add.l	%d5,%a5
	dbf	%d4,1b
9:	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	rts

/* Zero words. */
	.irp e,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21
z\e:	move.w	%d7,8*\e(%a1)
	move.w	%d7,8*\e(%a2)
	.endr
zend:	rts

/* Words from a word-aligned source. */
	.irp e,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21
w\e:	move.w	(%a0)+,%d0
	move.w	%d0,8*\e(%a1)
	move.w	%d0,8*\e(%a2)
	.endr
wend:	rts

/* Words from a source at an odd address, a byte at a time. */
	.irp e,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21
b\e:	move.b	(%a0)+,%d0
	move.b	%d0,8*\e(%a1)
	move.b	%d0,8*\e(%a2)
	move.b	(%a0)+,%d0
	move.b	%d0,8*\e+1(%a1)
	move.b	%d0,8*\e+1(%a2)
	.endr
bend:	rts

/* One word: a zero high byte, the next source byte low. offset is the
   word's own. */
	.globl	_vl_stdl_plane_lo
_vl_stdl_plane_lo:
	moveq	#0,%d0
	move.b	(%a0)+,%d0
	move.w	%d0,(%a1)
	move.w	%d0,(%a2)
	rts

/* One word: the next source byte high, a zero low byte. */
	.globl	_vl_stdl_plane_hi
_vl_stdl_plane_hi:
	move.b	(%a0)+,%d0
	lsl.w	#8,%d0
	clr.b	%d0
	move.w	%d0,(%a1)
	move.w	%d0,(%a2)
	rts

/* Entry points by word count: table[n] runs the last n words of a run. */
	.data
	.even
	.globl	_vl_stdl_plane_zero, _vl_stdl_plane_words, _vl_stdl_plane_bytes
_vl_stdl_plane_zero:
	.long	zend,z21,z20,z19,z18,z17,z16,z15,z14,z13,z12,z11
	.long	z10,z9,z8,z7,z6,z5,z4,z3,z2,z1,z0
_vl_stdl_plane_words:
	.long	wend,w21,w20,w19,w18,w17,w16,w15,w14,w13,w12,w11
	.long	w10,w9,w8,w7,w6,w5,w4,w3,w2,w1,w0
_vl_stdl_plane_bytes:
	.long	bend,b21,b20,b19,b18,b17,b16,b15,b14,b13,b12,b11
	.long	b10,b9,b8,b7,b6,b5,b4,b3,b2,b1,b0

/*
 * _vl_stdl_copy_rows: copies rows of whole longs between surfaces, as
 * the dirty-tile refresh does dozens of times a frame (16x16 tiles from
 * the tile buffer, sprite erasers) - id_vl_stdl.c,
 * VL_STDL_SurfaceToSurface.
 *
 *   void vl_stdl_copy_rows(uint8_t *dst, long dstStride,
 *                          const uint8_t *src, long srcStride,
 *                          long longs, long rows);
 *
 * longs is at most COPY_MAX. Each row jumps into an unrolled run of
 * long moves, longs of them from its end: 34 cycles a row and 20 a
 * long, where gcc's nested loops took about 60 and 30.
 */

#define COPY_MAX 48

	.globl	_vl_stdl_copy_rows
_vl_stdl_copy_rows:
	movem.l	%d2-%d3/%a2,-(%sp)
	move.l	16(%sp),%a1		/* dst */
	move.l	20(%sp),%d1		/* dstStride */
	move.l	24(%sp),%a0		/* src */
	move.l	28(%sp),%d2		/* srcStride */
	move.l	32(%sp),%d0		/* longs */
	move.l	36(%sp),%d3		/* rows */
	lsl.l	#2,%d0
	sub.l	%d0,%d1			/* what is left of each stride */
	sub.l	%d0,%d2
	lea	8f(%pc),%a2
	lsr.l	#1,%d0			/* 2 bytes of code a long */
	sub.l	%d0,%a2
	subq.l	#1,%d3
	bmi.s	9f
1:	jmp	(%a2)
	.rept	COPY_MAX
	move.l	(%a0)+,(%a1)+
	.endr
8:	add.l	%d2,%a0
	add.l	%d1,%a1
	dbf	%d3,1b
9:	movem.l	(%sp)+,%d2-%d3/%a2
	rts

/*
 * _vl_stdl_copy16: copies a 16x16 tile, 8 bytes a row, between a chunk
 * or surface and a surface - the tiles a scroll brings into the tile
 * buffer, and their copies to the pages (id_vl_stdl.c, VL_STDL_Tile16
 * and VL_STDL_CopyTile16).
 *
 *   void vl_stdl_copy16(uint8_t *dst, long dstStride,
 *                       const uint8_t *src, long srcStride);
 *
 * Unrolled: 56 cycles a row, where copy_rows' jump and loop take 74.
 */

	.globl	_vl_stdl_copy16
_vl_stdl_copy16:
	move.l	4(%sp),%a1		/* dst */
	move.l	8(%sp),%d1		/* dstStride */
	move.l	12(%sp),%a0		/* src */
	move.l	16(%sp),%d0		/* srcStride */
	subq.l	#4,%d1
	subq.l	#4,%d0
	.rept	16
	move.l	(%a0)+,(%a1)+
	move.l	(%a0),(%a1)
	add.l	%d0,%a0
	add.l	%d1,%a1
	.endr
	rts

/*
 * _vl_stdl_tile_run: n 16x16 unmasked tiles, the ith from src[i] (8
 * bytes a row, rows contiguous) to dst + i * step, on a surface whose
 * rows are stride bytes apart - a row or column of tiles a scroll
 * brings into the tile buffer (VL_STDL_TileRun).
 *
 *   void vl_stdl_tile_run(uint8_t *dst, long stride, long step,
 *                         const void *const *src, long n);
 *
 * n is at most 32768. About 800 cycles a tile, where a call of
 * copy16 a tile from C took 1,600.
 */

	.globl	_vl_stdl_tile_run
_vl_stdl_tile_run:
	movem.l	%d2-%d3/%a2,-(%sp)
	move.l	16(%sp),%a1		/* dst */
	move.l	20(%sp),%d1		/* stride */
	move.l	24(%sp),%d2		/* step */
	move.l	28(%sp),%a2		/* src */
	move.l	32(%sp),%d3		/* n */
	move.l	%d1,%d0
	lsl.l	#4,%d0
	sub.l	%d0,%d2			/* from below a tile to the next */
	subq.l	#4,%d1
	subq.l	#1,%d3
	bmi.w	9f
1:	move.l	(%a2)+,%a0
	.rept	16
	move.l	(%a0)+,(%a1)+
	move.l	(%a0)+,(%a1)
	add.l	%d1,%a1
	.endr
	add.l	%d2,%a1
	dbf	%d3,1b
9:	movem.l	(%sp)+,%d2-%d3/%a2
	rts

/*
 * _vl_stdl_copy_tiles: n 16x16 tiles from one surface to another with
 * the same row stride, the ith at byte offset off[i] in both - the
 * dirty-tile refresh's copies from the tile buffer to the page
 * (VL_STDL_CopyTiles).
 *
 *   void vl_stdl_copy_tiles(uint8_t *dst, const uint8_t *src,
 *                           long stride, const long *off, long n);
 *
 * n is at most 32768. About 940 cycles a tile.
 */

	.globl	_vl_stdl_copy_tiles
_vl_stdl_copy_tiles:
	movem.l	%d2-%d3/%a2-%a4,-(%sp)
	move.l	24(%sp),%a3		/* dst */
	move.l	28(%sp),%a4		/* src */
	move.l	32(%sp),%d1		/* stride */
	move.l	36(%sp),%a2		/* off */
	move.l	40(%sp),%d3		/* n */
	subq.l	#4,%d1
	subq.l	#1,%d3
	bmi.w	9f
1:	move.l	(%a2)+,%d0
	lea	(%a4,%d0.l),%a0
	lea	(%a3,%d0.l),%a1
	.rept	16
	move.l	(%a0)+,(%a1)+
	move.l	(%a0),(%a1)
	add.l	%d1,%a0
	add.l	%d1,%a1
	.endr
	dbf	%d3,1b
9:	movem.l	(%sp)+,%d2-%d3/%a2-%a4
	rts

/*
 * _vl_stdl_masked_rows: draws rows of a masked graphic's whole groups
 * (5 words a group: the mask, then the four planes) onto 16-pixel
 * groups of a surface - every sprite and foreground tile that is not on
 * a half group (id_vl_stdl.c, VL_STDL_BlitMasked).
 *
 *   void vl_stdl_masked_rows(uint8_t *dst, long dstStride,
 *                            const uint16_t *src, long srcStride,
 *                            long groups, long rows);
 *
 * Strides are bytes from one row's first group to the next's. A group
 * whose mask is all ones is skipped, one whose mask is zero copied as
 * two longs, any other merged as longs under the mask doubled: 112
 * cycles where gcc's word merge took about 190.
 */

	.globl	_vl_stdl_masked_rows
_vl_stdl_masked_rows:
	movem.l	%d2-%d7,-(%sp)
	move.l	28(%sp),%a1		/* dst */
	move.l	32(%sp),%d4		/* dstStride */
	move.l	36(%sp),%a0		/* src */
	move.l	40(%sp),%d5		/* srcStride */
	move.l	44(%sp),%d6		/* groups */
	move.l	48(%sp),%d3		/* rows */
	move.l	%d6,%d0
	lsl.l	#3,%d0
	sub.l	%d0,%d4			/* what is left of each stride */
	move.l	%d6,%d0
	lsl.l	#2,%d0
	add.l	%d6,%d0
	add.l	%d0,%d0
	sub.l	%d0,%d5
	subq.l	#1,%d6
	bmi.s	9f
	subq.l	#1,%d3
	bmi.s	9f
	moveq	#-1,%d7
1:	move.w	%d6,%d2
2:	move.w	(%a0)+,%d0
	beq.s	4f
	cmp.w	%d7,%d0
	beq.s	5f
	move.w	%d0,%d1
	swap	%d0
	move.w	%d1,%d0
	move.l	(%a1),%d1
	and.l	%d0,%d1
	or.l	(%a0)+,%d1
	move.l	%d1,(%a1)+
	move.l	(%a1),%d1
	and.l	%d0,%d1
	or.l	(%a0)+,%d1
	move.l	%d1,(%a1)+
	dbf	%d2,2b
	bra.s	6f
4:	move.l	(%a0)+,(%a1)+
	move.l	(%a0)+,(%a1)+
	dbf	%d2,2b
	bra.s	6f
5:	addq.l	#8,%a0
	addq.l	#8,%a1
	dbf	%d2,2b
6:	add.l	%d5,%a0
	add.l	%d4,%a1
	dbf	%d3,1b
9:	movem.l	(%sp)+,%d2-%d7
	rts
