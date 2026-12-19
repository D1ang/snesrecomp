# The LakeSnes files this project keeps itself

Six of LakeSnes's files live here instead of being taken from the
`ext/LakeSnes` submodule. They are exactly the six we changed.

They are here, and not as commits in the submodule, because the submodule's
remote belongs to somebody else: a commit we make there has nowhere to be
pushed, and a pointer to it cannot be resolved by anyone who clones this
repository. That is not a theoretical worry -- it is how this branch came to
carry a submodule pointer that existed on one machine only, which would have
made `main` unclonable had it been merged.

* Upstream: https://github.com/sp00nznet/LakeSnes (forked from angelo-wf)
* Taken from commit f07a9e09, which is also what `ext/LakeSnes` points at,
  so the two are in step and a later upstream version can be taken by
  copying the files in and re-applying the changes below.
* Licence: MIT, see `LICENSE.LakeSnes.txt`. Copyright (c) 2021-2023
  angelo_wf and contributors.

Every change is additive -- no upstream line is altered -- and together they
come to 162 lines.

## spc.c -- the door, and three measurements

* `g_spcRecompHook`: before each instruction `spc_runOpcode` offers the
  address to the hook; if a translated routine is registered there it runs
  and the interpreter does not. Everything in `src/spc_driver.c` depends on
  this, which is why this one file cannot come from the submodule.
* `g_spc_tick_count`: the chip's own clock. A translated routine has to
  charge the same time the instructions it replaces did, so it reads and
  advances this.
* `SNESRECOMP_SPC_CYCLES`, `SNESRECOMP_SPC_MAP`, `SNESRECOMP_SPC_WHEN`:
  what each instruction costs, which addresses the chip reached, and its
  clock and registers on arrival at one address.

`SNESRECOMP_SPC_LEFT` and `SNESRECOMP_SPC_SPAN` are deliberately *not* here.
They sit in `src/spc_func_table.c`, in the hook itself -- which is where the
information actually is, and where a measurement survives a revert of a
vendored file. `SPC_LEFT` was lost that way once already.

## apu.c -- counts the clock

Defines and advances `g_spc_tick_count`, and adds `SNESRECOMP_APU_PORTS`.
Without this the translated driver has no clock to charge, so the build
does not link with `SNESRECOMP_EMULATED_APU=ON`.

## dma.c -- two real bugs

`dma_init` did not initialise, and a transfer charged time even while C was
driving the picture (`g_dma_atomic`, which `src/bus.c` sets). Both are bugs
in LakeSnes rather than things this project needs specially, and they would
be worth offering upstream.

## snes.c, ppu.c, dsp.c -- smaller

A fixed initial state for the work memory (`snes.c`), `calloc` for `malloc`
(`ppu.c`), and diagnostics (`dsp.c`).

These three are not needed to link. They are kept here because leaving them
out would make a build with `SNESRECOMP_EMULATED_*=ON` behave differently
from the one every conformance figure in `docs/` was measured against -- the
work memory's initial state alone is enough to change what a comparison
shows.
