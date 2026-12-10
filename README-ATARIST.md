# Omnispeak for the Atari STE

Commander Keen 4-6 (Omnispeak) on the Atari STE and Mega STE, and on a
plain ST and a TT without the STE's scroll registers, built on
[STDL](https://github.com/neilrackett/atarist-stdl), the planar-native
SDL 1.2 subset for the ST. Work in progress: Keen 4 plays from the
intro through the menus, the world map and the levels; sound is a
square-wave approximation and there is no music yet.

## Requirements

- An Atari STE or Mega STE for the best result: Keen's smooth
  scrolling uses the STE's video base, LINEWIDTH and HSCROLL
  registers, at no cost to the frame.
- A plain ST, a Mega ST or a TT also runs it. They have no such
  registers, so each frame's 320x200 window is copied into the screen
  instead. A TT copies it at any pixel, so its scrolling is as smooth
  as an STE's. A plain ST copies it in 16-pixel steps across (up and
  down stays smooth), because copying it off those steps takes its
  CPU 80-164 ms a frame against 21; a machine with a BLiTTER, such as
  a Mega ST, copies at any pixel in about 18 ms. The BLiTTER can only
  reach ST RAM, so on such a machine with alt-RAM the game moves its
  screen page into ST RAM, and steps by 16 pixels if there is no room
  there. A Falcon takes the same path as a TT but has not been tried.
- 4MB. In Hatari 2MB runs out of memory before the first demo and
  1MB goes back to the desktop. A TT's TT-RAM counts: the program
  loads and allocates there when it can.
- A hard disk or emulated GEMDOS drive holding the game files.

## Installing

1. Copy `KEEN.TOS` to a folder on the ST.
2. Copy the Keen data files next to it, with uppercase names:
   `EGAGRAPH.CK4`, `GAMEMAPS.CK4`, `AUDIO.CK4` (Keen 4 v1.4 EGA; the
   shareware episode is at https://davidgow.net/keen/4keen14.zip), and
   the Omnispeak files from `data/keen4/` (`ACTION.CK4`, `EGAHEAD.CK4`,
   `GFXINFOE.CK4` and friends). The build copies those into `dist/`.
3. Run `KEEN.TOS` from the desktop. Options go in `OMNISPK.CFG` next to
   it (string values quoted: `logLevel = "normal"`); the game writes
   `OMNISPK.LOG` and its saves there.

The episode is chosen by which data files are present, as on other
platforms.

## Controls

The DOS keys: arrows move, Ctrl jumps, Alt pogos, Space fires, Enter
for the status screen, Esc for the menu, F1 help. Keypad 7/9/1/3 are
the diagonals (Home/PgUp/End/PgDn). Undo is Esc and Help is F1.

**M toggles the music.** This is an addition, not a key the DOS
original had. The music replay costs real frame time on a slow machine:
the sound service runs at 560 Hz while a track plays and 140 Hz when it
does not, and it runs from the vertical blank, so it is charged to the
frame. Turning it off is worth roughly 4-6 ms a frame in a busy level.
Sound effects are unaffected.

A joystick in port 1 is Keen's joystick 1 (fire = jump; pogo and fire
stay on the keyboard). A pad through an Xpad provider adds B (pogo),
X (fire), Y, Start and Select as Keen's buttons 1-5.

## Building

Cross-compiles with `m68k-atari-mint-gcc` via
[atarist-toolkit-docker](https://github.com/sidecartridge/atarist-toolkit-docker).
STDL comes from the `stdl/` submodule (pinned at v1.39.0; v1.14.0 brought
the hardware-scroll module, the tone device and the OPL translator) and is built into `stdl/libstdl.a`
automatically:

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
say which display a run used. Hatari cannot give a 68000 alt-RAM, so
the move of the screen page into ST RAM is tested on its TT with TT-RAM
(`--ttram 8 --addr24 off`): `EXTRA_CFLAGS=-DVL_STDL_TEST_STRAM=1` takes
that path there and logs each move, and `=2` acts as if no ST RAM were
left, so the window steps by 16.

`DEBUG=1` builds `KEEND.TOS` with `-g -O1` and traces log messages to
the console; `EXTRA_CFLAGS=-DCK_STDL_PROFILE` adds a frame-rate,
blit-count, game-clock and per-phase timing trace to the log, which is
how the performance work above was measured;
`EXTRA_CFLAGS=-DCK_STDL_PROFILE` adds start-up and level-load timing
to the log. `make -f Makefile.atarist run` launches the result in
Hatari on the host.

## How it works

- `src/id_vl_stdl.c` is the video backend, shaped like the DOS EGA one:
  the screen is a pair of 336x224 pages whose base pointers drift as
  Keen scrolls tile by tile, and `STDL_SetScrollWindow` shows the
  320x200 window at the pixel offset the refresh manager asks for. All
  drawing is planar; 16x16 tiles, bitmaps and sprites are converted to
  ST interleaved planar format once when the cache manager expands
  them (`src/id_vl_stdl.h`), so the hot blits are word operations.
- `src/id_in_stdl.c` maps IKBD scancodes onto Keen's PC scancodes.
- `src/id_sd_stdl.c` runs Keen's 140/560Hz sound service from STDL's
  VBL callback paced by the 200Hz system counter, so the 70Hz game
  clock is exact. The AdLib music and effects (streams of OPL
  register writes) go to STDL's OPL translator one write at a time;
  it keys the nine channels as notes in STDL's tone device, with each
  note's volume from the OPL carrier level, the PC speaker has a slot
  of its own, and STDL plays the three most recently keyed on the
  YM2149's tone voices.
- Engine changes for the 68000: a table-driven Huffman decoder with a
  68000 assembly inner loop, batched graphics-chunk reads (one GEMDOS
  read per run of chunks), a hashed block index in the memory manager,
  a tokenizer that walks its buffer directly, and the big-endian font
  fix (the cache manager was byte-swapping a header the font reader
  already read byte-wise).

## Known limitations

- Music and effects are a three-voice square-wave cover of the AdLib
  score, not the OPL sound: the nine OPL channels and the PC speaker
  share the YM2149's three tone voices by last-note priority (STDL's
  tone device), so chords beyond three notes lose their oldest note.
  Verified in Hatari's sound capture.
- Start-up parses the Omnispeak data files: about 8 s on a plain STE
  and 4 s on a Mega STE. Level 1 of Keen 4 takes about 6 s to load on a Mega
  STE and 12 s on an STE (Huffman expansion, sprite pre-shifting and
  chunk reads, in that order); a batched reader and an assembly
  decoder are the obvious next steps.
- Frame rate, measured in Hatari, and it depends heavily on the scene
  because the cost is dominated by how many tiles the refresh manager
  has to redraw:

  | Scene | blits/frame | Mega STE | Plain 8 MHz STE |
  | --- | --- | --- | --- |
  | World map | 4-6 | ~28 fps | ~21 fps |
  | In a level | 30-60 | ~9-12 fps | ~5-7 fps |

  The world-map figure is the engine's own ceiling rather than the
  hardware's: the refresh manager paces itself to a minimum of two
  70 Hz tics, capping it near 35 fps, and spends the rest of the frame
  waiting. In a level nothing is waiting, and roughly half the frame is
  pixel copying, so the blitters are the remaining target there. The
  display itself updates every vertical blank (STDL arms the STE video
  base early so a scroll is on screen at the next blank rather than the
  one after).

  The machines that copy the window, against an STE, over the attract
  loop's first 20 demos in Hatari (a demo draws the same frames on
  every machine; level loads left out):

  | Machine | Display | ms a frame | present (with any copy) |
  | --- | --- | --- | --- |
  | Plain STE | hardware scroll | 72.5 | 2.7 |
  | Plain ST | copy, 16-pixel steps | 91.1 | 25.1 |
  | Plain ST with a BLiTTER | copy, any pixel | 87.6 | 21.5 |
  | TT (first two demos) | copy, any pixel | 49 | 7-9 |

  The copying machines draw into a single page, so they redraw about
  half the tiles an STE does. The TT spends 32-37 ms of its frame
  waiting for the demo's fixed pace of three tics a frame, so its real
  rate in play is higher than a demo shows.
- The refresh manager clamps elapsed time to `rf_maxTics` tics of its
  70 Hz clock, so with the stock value of 5 a frame slower than 14 fps
  makes the game run in slow motion rather than merely less smoothly.
  The shipped `OMNISPK.CFG` sets `rf_maxTics = 10`, which keeps real
  time down to 7 fps. The trade is a coarser physics step when a frame
  is that slow, so fast objects take bigger jumps between collision
  checks; raise or lower it to taste. Demo playback ignores the setting
  and always uses a fixed 3 tics a frame, deliberately, so that a demo
  replays identically regardless of speed.
- The border colour tricks of the DOS version are ignored (the ST
  border is always colour 0).
- None of this has run on real hardware yet, only in Hatari. The one
  part with a known hardware risk is the smooth scrolling: STDL times
  it against the STE video counter reading back during the vertical
  blank, which emulators and real silicon have been known to differ
  on. If it were wrong the picture would scroll in whole 16-pixel
  steps with the fine offset stuck, rather than tearing.
