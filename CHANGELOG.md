# Changelog

All notable changes to this project. Format: [Keep a Changelog](https://keepachangelog.com/en/1.1.0/);
versions follow SemVer once the first one is tagged (none yet).

## [Unreleased]

### Added
- `SNESRECOMP_SPC_LEFT=<file>`: every address of the sound driver the chip
  still runs itself, and how often. It sits in the hook, so it reports what
  the translation has not yet taken over -- which the count of translated
  call targets does not, since the driver's main loop is called by nothing.
- `SNESRECOMP_SPC_SPAN=<file>`: the smallest and largest number of cycles
  each address has cost. `SNESRECOMP_SPC_CYCLES` keeps only the last figure,
  which for a branch is whichever path ran last; a translated branch built on
  that figure is wrong down one of its two ways.
- `SNESRECOMP_SPC_SPEND=<file>`: calls and total cycles per translated
  routine. `SNESRECOMP_APU_PORTS=<file>`: every port write with the chip's
  own clock beside it.
- `SNESRECOMP_DSP_LOG=1` (a line a frame with the sound chip's eight voices as
  sample:pitch), `SNESRECOMP_APU_LOG=1` (every byte written to the sound chip)
  and `SNESRECOMP_ARAM_DUMP=<file>` (its memory at exit). Two runs compared
  this way say whether the music itself came out the same.
- The mouse's own speed setting now steps on when the console pulses the latch
  ($4016 1 then 0), which is how a game changes it. Controller > "SNES mouse"
  (or `SNESRECOMP_SNES_MOUSE=1`) holds the host pointer in the window, hides
  it, and passes movement on scaled by that speed; off, the game's cursor is
  put where the host pointer is, as before.
- `recomp_set_frames_native()`: tells the runtime that the recompiled code
  drives the frames itself. A body may then wait for a frame anywhere and call
  any C body, and `recomp_set_redirect()` says once that it has nowhere to hand
  the work to instead of failing silently.
- `SNESRECOMP_EXECLOG=<file>`: at exit, how often each ROM instruction still ran
  (timed CPU and interpreter), what native code handed to the interpreter and
  which C bodies ran that are not intercepts themselves.
- `SNESRECOMP_PAD_SCRIPT="frame[-end]:BTN[+BTN] ..."`: scripted port-1 joypad for
  headless runs; when set it is the only input, so a run is reproducible (#10).
- `--headless` and `--record out.mp4` via `snesrecomp_parse_args()`: no window,
  renderer, audio device or pacing; `--record` pipes every frame to ffmpeg (#1).
- `recomp_input_set_mouse_cursor_addr()`: steers a game's own cursor onto the
  host pointer; `SNESRECOMP_MOUSE_SCRIPT` takes absolute `frame:@x:@y:btn` steps (#2).
- Lockstep validation: `recomp_timed_add_validate()` /
  `recomp_timed_validate_report()` run a recompiled function and the genuine
  routine from the same state and compare memory, registers and flags (#3).
- `tools/autogen.py` and `<snesrecomp/gen_ops.h>`: lift profiled 65816 routines
  to C against the runtime (#5).
- `NOTICE` and `LICENSES/` for LakeSnes, Dear ImGui and stb_image_write;
  `CHANGELOG.md`, `ROADMAP.md`, `CONTRIBUTING.md`, `docs/` (#6).

### Changed
- The six LakeSnes files this project changed (`spc.c`, `apu.c`, `dma.c`,
  `snes.c`, `ppu.c`, `dsp.c`) are kept in `ext/lakesnes-local` instead of as
  commits in the submodule, whose remote belongs to somebody else. The
  submodule points at upstream f07a9e09, the same as before. See
  `ext/lakesnes-local/PROVENANCE.md`.
- LakeSnes bumped to include LakeSnes#2 and LakeSnes#3 (#11): the Super FX
  (GSU-2) core is rewritten from fullsnes, and the DSP-1 is a clean-room
  rewrite replacing Snes9x-derived code (mitaudit#2). Super FX titles run for
  the first time (Stunt Race FX reaches a race). DSP-1 titles (Super Mario
  Kart) get exact math instead of the old tables, so the numbers differ by a
  unit or two and AI/physics drift from the old build after a few seconds.
- LakeSnes bumped to include LakeSnes#1 (#4).

### Fixed
- The submodule pointer on this branch referenced a LakeSnes commit that
  existed on one machine only, so the branch could not be cloned and built
  anywhere else.
- The sound chip was given a whole frame of time on top of what the waiting
  loops had already run it, so with the recompiled frame driver it gained about
  9% a frame: music played too fast and too high, and the sound output
  overran. It is now given only what is owed.
- Sound fell further and further behind (up to 4 seconds). Frames are now
  paced against fixed deadlines at the cartridge's own rate (PAL 50 Hz instead
  of about 60), the samples the DSP really produced are queued, and the output
  rate is nudged (at most 1.5%) to keep about 64 ms waiting, never over 250 ms.
  `SNESRECOMP_AUDIO_LOG=1` prints frame rate, delay and dropouts.
- Native code that presents its own frame inside the timed loop is reported
  (once) instead of silently distorting the timing.
- Super FX games hung: the old GSU core mis-decoded much of the opcode map
  (LakeSnes#2, picked up by #11).
- SNES Mouse reported Left and Right swapped: the packet sends Right first
  (LakeSnes#1, picked up by #4). Every title using `SNES_INPUT_MOUSE` sees it.
- `examples/minimal` did not link with SDL2main (no `SDL_main`): it now
  includes `<SDL.h>` (#6).
