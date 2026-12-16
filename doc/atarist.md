# The Atari ST port: how it works

Technical notes for anyone working on the port. The player's guide is
[README.md](../README.md).

## Building and testing

Cross-compiles with `m68k-atari-mint-gcc` via
[atarist-toolkit-docker](https://github.com/sidecartridge/atarist-toolkit-docker).
STDL comes from the `stdl/` submodule (pinned at its `sideblaster`
branch, to be v1.41.0, for MD/SideBlaster's OPL3; v1.14.0 brought the
hardware-scroll module, the tone device and the OPL translator) and is
built into `stdl/libstdl.a` automatically:

```
git submodule update --init --recursive
STCMD_NO_TTY=1 stcmd make -C src -f Makefile.atarist
```

Without the submodule the Makefile falls back to a sibling checkout
`../atarist-stdl`; `stcmd` mounts one directory, so that layout needs
the parent of both mounted
(`ST_WORKING_FOLDER=$PWD stcmd make -C atarist-omnispeak/src ...`).

Testing defaults to a plain STE: `make -f Makefile.atarist run`
launches Hatari with `--machine ste`, and `MACHINE=megaste` overrides
it. Measure on both, but treat the plain STE as the number that
matters, since a Mega STE is about twice as fast and will flatter
anything measured only there. `MACHINE=st` and `MACHINE=tt` run the
copying display instead (a TT wants a 512K TOS image, such as EmuTOS's
`etos512uk.img`, in Hatari's configuration). The log's `VL_STDL:` lines
say which display a run used.

Hatari cannot give a 68000 alt-RAM, so moving the screen pages into ST
RAM has test builds of its own:

- `EXTRA_CFLAGS=-DVL_STDL_TEST_STRAM=1` takes the BLiTTER's path on a
  TT with TT-RAM (`--ttram 8 --addr24 off`), whose heap is in TT-RAM,
  and logs each move.
- `=2` acts as if no ST RAM were left, so the window steps by 16.
- `=3` treats every page `malloc` gives as alt-RAM on any machine, so
  an STE moves its hardware-scroll pages and an ST with a BLiTTER its
  copy page.

`DEBUG=1` builds `KEEND.TOS` with `-g -O1` and traces log messages to
the console. `EXTRA_CFLAGS=-DCK_STDL_PROFILE` adds a frame-rate,
blit-count, game-clock and per-phase timing trace to the log, and
start-up and level-load timing, which is how the figures below were
measured.

## How it works

- `src/id_vl_stdl.c` is the video backend, shaped like the DOS EGA one:
  on an STE the screen is a pair of 336x224 pages whose base pointers
  drift as Keen scrolls tile by tile, and `STDL_SetScrollWindow` shows
  the 320x200 window at the pixel offset the refresh manager asks for.
  All drawing is planar; 16x16 tiles, bitmaps and sprites are converted
  to ST interleaved planar format once when the cache manager expands
  them (`src/id_vl_stdl.h`), so the hot blits are word operations.
- A machine without the STE's scroll registers (a plain ST, a TT, a
  Falcon) draws into a single page that is never shown, and present
  copies its window into STDL's own screen pages and flips, as the SDL
  backends do. A TT copies at any pixel. A plain ST's CPU copies a
  window on its 16-pixel groups in 20.7 ms and one off them in
  80-164 ms, so it steps by 16 across; a BLiTTER takes any x in about
  18 ms.
- The Shifter and the BLiTTER see only ST RAM, and `KEEN.TOS` mallocs
  from alt-RAM where a machine has some, so the backend moves a screen
  page that lands there into ST RAM (`VL_STDL_PlaceInStRam`).
- `main` checks the free memory before anything else and stops with a
  message below the measured minimum (`CK_STDL_MIN_FREE_K`).
- `src/id_in_stdl.c` maps IKBD scancodes onto Keen's PC scancodes.
- `src/id_sd_stdl.c` runs Keen's 140/560Hz sound service from STDL's
  VBL callback paced by the 200Hz system counter, so the 70Hz game
  clock is exact. The AdLib music and effects (streams of OPL
  register writes) go to STDL's OPL translator one write at a time;
  it keys the nine channels as notes in STDL's tone device, with each
  note's volume from the OPL carrier level, the PC speaker has a slot
  of its own, and STDL plays the three most recently keyed on the
  YM2149's tone voices. With MD/SideBlaster (a Multi-device cartridge
  with an OPL3) on a machine with DMA sound, STDL sends the writes to
  that chip instead, and the music is the AdLib's own, drums included,
  through the DMA at 12,517 Hz. Each service tick calls
  `STDL_OplDelay` with the tick's length first, so a VBL's burst is
  played with the PC's spacing. The PC speaker stays on the YM.
- Engine changes for the 68000: a table-driven Huffman decoder with a
  68000 assembly inner loop, batched graphics-chunk reads (one GEMDOS
  read per run of chunks), a hashed block index in the memory manager,
  a tokenizer that walks its buffer directly, and the big-endian font
  fix (the cache manager was byte-swapping a header the font reader
  already read byte-wise).
- The refresh manager's tiles go through calls of their own
  (`VL_STDL_TileRun`, `VL_STDL_CopyTiles`, `VL_STDL_Tile16m`): a row or
  column brought in by a scroll is drawn in one call, the dirty tiles
  are copied to the page in batches, and the copying is unrolled
  68000 assembly. Through the generic blits, one call a tile, a tile
  spent as long on calls and clipping as on its pixels. A background
  tile with a foreground tile over it is drawn from a 256-entry cache
  of the two composited (`RFL_Composite` in `src/id_rf.c`), since a
  level repeats the same few hundred pairs and the masked draw costs
  two and a half times the copy. The tileinfo lookups and the sprite
  table lookup are inline, and the play loop's collision pass first
  finds whether any pair touches at all, which most frames none does.
- `VL_STDL_PaceFrame` holds each frame of play back to a steady number
  of VBLs (`vl_frameVBLs`, below).

## Performance

Measured in Hatari. Start-up parses the Omnispeak data files: about
8 s on a plain STE and 4 s on a Mega STE. Level 1 of Keen 4 takes about
6 s to load on a Mega STE and 12 s on an STE (Huffman expansion, sprite
pre-shifting and chunk reads, in that order).

The frame rate depends heavily on the scene, because the cost is
dominated by how many tiles the refresh manager has to redraw:

| Scene | blits/frame | Mega STE | Plain 8 MHz STE |
| --- | --- | --- | --- |
| World map | 4-6 | ~28 fps | ~21 fps |
| In a level | 30-60 | ~9-12 fps | ~5-7 fps |

The world-map figure is the engine's own ceiling rather than the
hardware's: the refresh manager paces itself to a minimum of two 70 Hz
tics, capping it near 35 fps, and spends the rest of the frame waiting.
In a level nothing is waiting, and roughly half the frame is pixel
copying, so the blitters are the remaining target there. The display
itself updates every vertical blank (STDL arms the STE video base early
so a scroll is on screen at the next blank rather than the one after).

The machines that copy the window, against an STE, over the attract
loop's first 20 demos (a demo draws the same frames on every machine;
level loads left out):

| Machine | Display | ms a frame | present (with any copy) |
| --- | --- | --- | --- |
| Plain STE | hardware scroll | 72.5 | 2.7 |
| Plain ST | copy, 16-pixel steps | 91.1 | 25.1 |
| Plain ST with a BLiTTER | copy, any pixel | 87.6 | 21.5 |
| TT (first two demos) | copy, any pixel | 49 | 7-9 |

The copying machines draw into a single page, so they redraw about half
the tiles an STE does. The TT spends 32-37 ms of its frame waiting for
the demo's fixed pace of three tics a frame, so its real rate in play
is higher than a demo shows.

The refresh manager clamps elapsed time to `rf_maxTics` tics of its
70 Hz clock, so with the stock value of 5 a frame slower than 14 fps
makes the game run in slow motion rather than merely less smoothly. The
shipped `OMNISPK.CFG` sets `rf_maxTics = 10`, which keeps real time
down to 7 fps. The trade is a coarser physics step when a frame is that
slow. Demo playback ignores the setting and always uses a fixed 3 tics
a frame, so that a demo replays identically regardless of speed.

### Frame pacing

On a plain STE scrolling felt jerky even with hardware scrolling, and
the frame rate was not the cause. The demos, run with their fixed pace
of 3 tics lifted (the profiling build's `rf_demoFree`) so frames come
as fast as the work allows, as in play, showed frames for uneven
numbers of VBLs:

| Build | 1 VBL | 2 | 3 | 4 | 5+ | fps |
| --- | --- | --- | --- | --- | --- | --- |
| Before the tile work | 16% | 51% | 19% | 7% | 7% | 20.9 |
| Tile work, unpaced (`vl_frameVBLs = 1`) | 21% | 55% | 16% | 3% | 5% | 23.1 |
| Tile work, paced (default) | 0% | 27% | 67% | 2% | 4% | 17.6 |

A frame's logic moves everything by the time since the last frame, so
a frame shown for one VBL after one shown for three moves the scroll
three times as far for a third of the time. The uneven frames are the
ones that cross a tile boundary: a row or column of 21 or 14 new tiles
cost about 79 ms of work against 39 ms for a frame without one. The
tile work above brings those to about 59 ms and 36 ms, which still
straddles two VBLs, so `VL_STDL_PaceFrame` holds frames to the
slowest common pace, 3 VBLs (16.7 fps) while scrolling, and steps down
to 2 after about two seconds of frames that fit. The 70 Hz game clock
against 50 Hz VBLs still makes 3-VBL frames advance 4 or 5 tics, by
4, 4, 4, 4, 5. On a plain ST pacing costs less: 14.2 fps against 15.0
unpaced, with frames whose time differs from the last falling from 61%
to 33%.

A third page would not help: a frame waited about 0.27 ms on average
for the previous flip, so the CPU was never held up by the display.
Triple buffering helps a machine whose frames finish faster than the
flips; on an 8MHz 68000 the frames are the slow part.

The music replay costs real frame time on a slow machine: the sound
service runs at 560 Hz while a track plays and 140 Hz when it does not,
from the vertical blank, so it is charged to the frame. Turning it off
(M) is worth roughly 4-6 ms a frame in a busy level.

## Known limitations

- Without MD/SideBlaster, music and effects are a three-voice
  square-wave cover of the AdLib score: the nine OPL channels and the
  PC speaker share the YM2149's three tone voices by last-note
  priority (STDL's tone device), so chords beyond three notes lose
  their oldest note. With it, the AdLib's FM is heard about 0.15 s
  after the PC would have played it.
- The border colour tricks of the DOS version are ignored (the ST
  border is always colour 0).
- None of this has run on real hardware yet. The one part with a known
  hardware risk is the smooth scrolling: STDL times it against the STE
  video counter reading back during the vertical blank, which emulators
  and real silicon have been known to differ on. If it were wrong the
  picture would scroll in whole 16-pixel steps with the fine offset
  stuck, rather than tearing.
