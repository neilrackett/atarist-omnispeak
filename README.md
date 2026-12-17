# Commander Keen for Atari ST

<img src="./doc/hero.gif" alt="Commander Keen 4 scrolling smoothly on an Atari STE" width="640" height="400"/>

Commander Keen 4-6 for the Atari ST, by [Neil Rackett](https://neilrackett.com/atarist)

## Introduction

_Commander Keen in Goodbye, Galaxy!_ (id Software, 1991) is finally available on the Atari ST, thanks to this native port of the brilliant [Omnispeak](https://github.com/sulix/omnispeak) project, David Gow's open-source reimplementation of the Keen 4-6 engine.

It uses hardware scrolling if it's supported and a blitter or software fallback when it's not, and was built using [STDL](https://neilrackett.com/atarist/atarist-stdl).

## Requirements

- Atari ST, TT or Falcon
- 4MB RAM, including TT/Alt-RAM
- 3MB hard disk space
- Colour monitor 

## Installing

1. Download `KEEN.ZIP` from the [release page](https://neilrackett.com/atarist/atarist-omnispeak).
2. Add the game's data files, `EGAGRAPH.CK4`, `GAMEMAPS.CK4` and `AUDIO.CK4` from [Keen 4 shareware episode](https://davidgow.net/keen/4keen14.zip). 
3. Run `KEEN.TOS`.

## Controls

You can play using keyboard, joystick or gamepad:

| Key          | Joystick   | Gamepad            | Action                |
| ------------ | ---------- | ------------------ | --------------------- |
| Arrow keys   | Directions | D-pad / left stick | move Keen             |
| Ctrl         | Fire       | A                  | jump                  |
| Alt          |            | B                  | pogo                  |
| Space        |            | X                  | fire                  |
| Esc          |            | Y                  | menu                  |
| Enter        |            | Start              | status screen         |
| F1           |            |                    | help                  |
| M            |            |                    | music on / off        |

Keypad 7, 9, 1 and 3 move diagonally, and so do Home, Page Up, End and
Page Down. **M** is an addition the DOS original did not have: turning
the music off gives a slow machine back a few milliseconds a frame,
and the sound effects carry on.

Gamepads are supported via [Xpad](https://neilrackett.com/atarist/atarist-xpad) providers, including [MD/Sidepad](https://neilrackett.com/atarist/md-sidepad) and [COMpad](https://neilrackett.com/atarist/pico-compad).

## Configuration

Options go in `OMNISPK.CFG`, a plain text file next to `KEEN.TOS`, with
string values in quotes, e.g. `logLevel = "normal"`.

`rf_maxTics` is the one most worth knowing about. When a frame takes
longer than this many 70th-of-a-second tics, the game runs in slow
motion rather than skipping ahead. The DOS value of 5 does that below
14 frames a second, which a busy level on an 8MHz machine can be, so
the shipped file sets 10: real speed down to 7 frames a second, at the
cost of bigger jumps between collision checks when it is that slow.

`vl_frameVBLs` sets how evenly frames are shown. An 8MHz machine takes
two to four 50Hz screen refreshes to draw a frame, and frames shown for
uneven times make scrolling look jerky even when the frame rate is
fine, so the game holds every frame to the same number of refreshes:
3 on an ST, an STE or a Mega STE (16.7 frames a second), which an 8MHz
STE keeps up nearly everywhere, and 2 on a TT or a Falcon. Set 2 to 6
to choose the number yourself: 2 is 25 frames a second, which a 16MHz
Mega STE keeps up in most levels and an 8MHz STE in the quieter ones,
and 4 suits a plain ST in the busiest levels. Set 0 to have the game
choose as it goes: the fewest refreshes that the last few seconds'
frames fitted in, up to 4, slower once several frames have come late
and faster again once they would all have fitted. Set 1 to show each
frame as soon as it is ready: a slightly higher frame rate, but less
even.

`vl_evenTics` makes a paced game move by the same step every frame. The
game's clock ticks 70 times a second and the screen refreshes 50 times,
so the time between frames comes out as 3, 3, 3, 3, 2 ticks or 4, 4, 4,
4, 5, and a scroll that follows it jolts every fifth frame. By default
(1) every frame moves by the nearest whole number of ticks instead,
which runs the game 7% fast at 2 or 4 refreshes a frame and 5% slow at
3. Set 0 for the exact speed and the uneven steps.

## Work in progress

Keen 4 is the episode played so far: from the intro, through the menus
and the world map, into the levels. Music and sound effects are a three-voice
YM2149 cover of the AdLib score, so chords lose notes. Starting the game and 
loading a level take a few seconds on an 8MHz machine.

### Feedback

Please [submit an issue](https://github.com/neilrackett/atarist-omnispeak/issues)
or [open a pull request](https://github.com/neilrackett/atarist-omnispeak/pulls)
if you find anything that doesn't work or if you'd like to help make it
better. Reports from real hardware are especially welcome.

Please include as much information as possible, including:

- The Atari model and TOS version (ST, STE, Mega ST, Mega STE, TT, Falcon)
- The amount of RAM you have installed
- Any devices you have connected
- The exact steps to reproduce the issue
- `OMNISPK.LOG` from the game's folder

### To-do

- Faster start-up and level loading
- Keen 5 and 6

## Building

With [atarist-toolkit-docker](https://github.com/sidecartridge/atarist-toolkit-docker)
installed:

```
git submodule update --init --recursive
stcmd make -C src -f Makefile.atarist
```

That produces `dist/KEEN.TOS`, with the Keen 4 data files from
`data/keen4` beside it. [doc/atarist.md](doc/atarist.md) explains how
the port works, and how to build and measure it.

## Credits

- [David Gow](https://davidgow.net/keen/omnispeak.html) and the
  Omnispeak contributors (see [AUTHORS](AUTHORS)), whose reimplementation
  made this port possible.
- id Software, for Commander Keen.

## License

Omnispeak is free software under the
[GNU General Public License, version 2](LICENSE), and the Atari ST
changes are under the same terms. Its original documentation is in
[README](README).

[STDL](https://neilrackett.com/atarist/atarist-stdl), the display and
sound library underneath, is a separate project under
LGPL-2.1-or-later.

Commander Keen and its data files are copyright id Software; no game
data is distributed here.
