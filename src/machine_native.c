/* The machine the cartridge sits in: the beam that walks the screen, the
 * clock everything hangs off, the interrupts, the bus, and the few
 * registers the processor talks to the rest of the machine through.
 *
 * What this game asks of it was measured over the title, draw and gnat
 * scenarios -- writes and reads of $4200-$421F:
 *
 *   $420B  start a transfer            18400 writes   the game's workhorse
 *   $4200  interrupts and joypads       9083 writes   about once a frame
 *   $4212  in vblank, joypad busy      18090 reads
 *   $4210  did an interrupt happen       9045 reads
 *   $4218-$421F  the latched joypads   99540 reads    all eight bytes, every frame
 *   $4202/$4203  multiply               2428 writes
 *   $4216/$4217  its result             2908 reads
 *
 * Three things that are written and then never used again, three times
 * each, at startup: the divider at $4204-$4206, whose result at
 * $4214/$4215 is never read once; the two interrupt timers at
 * $4207-$420A, which stay at zero; and $420D, which stays at zero, so the
 * cartridge is read at the slow speed from beginning to end. $4200 only
 * ever holds $00, $01 or $81 -- the joypads and the vblank interrupt --
 * so the bits that would arm the timers are never set and the timer
 * interrupt cannot fire in this game. $4201 stays at zero, which is also
 * what keeps the light-gun latch below from ever going off.
 *
 * All of it is implemented anyway. A machine that only does what one game
 * asks is not a machine, and the parts that go unused here cost a handful
 * of lines each.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "snes.h"
#include "cpu.h"
#include "apu.h"
#include "dma.h"
#include "ppu.h"
#include "cart.h"
#include "input.h"
#include "dsp1.h"
#include "statehandler.h"

/* The sound chip runs off its own crystal, not off the machine's, so the
 * two drift and the chip is run in arrears. These are how many of its
 * cycles fit in one of the machine's: 32040 samples a second, 32 cycles a
 * sample, against 1364 cycles a line over 262 lines at 60 frames, or 312
 * lines at 50. */
static const double apuCyclesPerMaster    = (32040 * 32) / (1364 * 262 * 60.0);
static const double apuCyclesPerMasterPal = (32040 * 32) / (1364 * 312 * 50.0);

static void snes_runCycle(Snes* snes);
static void snes_catchupApu(Snes* snes);
static uint8_t snes_readReg(Snes* snes, uint16_t adr);
static void snes_writeReg(Snes* snes, uint16_t adr, uint8_t val);
static uint8_t snes_rread(Snes* snes, uint32_t adr);
static int snes_getAccessTime(Snes* snes, uint32_t adr);

/* ---- the machine itself ---- */

Snes* snes_init(void) {
    /* calloc, and then work memory as a hard reset leaves it. The 128 KiB
     * of work memory lives in this struct, so with malloc the machine
     * started on whatever the heap held: zeroes on fresh pages, something
     * else once the heap had been used. Two builds of the same code then
     * began with different memory, and the game reads a few words before
     * it writes them, so the picture differed. Power-on memory is not zero
     * on the real thing either -- see snes_reset. */
    Snes* snes = calloc(1, sizeof(Snes));
    memset(snes->ram, 0x55, sizeof(snes->ram));
    snes->cpu = cpu_init(snes, snes_cpuRead, snes_cpuWrite, snes_cpuIdle);
    snes->apu = apu_init(snes);
    snes->dma = dma_init(snes);
    snes->ppu = ppu_init(snes);
    snes->cart = cart_init(snes);
    snes->input1 = input_init(snes);
    snes->input2 = input_init(snes);
    snes->palTiming = false;
    return snes;
}

void snes_free(Snes* snes) {
    cpu_free(snes->cpu);
    apu_free(snes->apu);
    dma_free(snes->dma);
    ppu_free(snes->ppu);
    cart_free(snes->cart);
    input_free(snes->input1);
    input_free(snes->input2);
    free(snes);
}

void snes_reset(Snes* snes, bool hard) {
    cpu_reset(snes->cpu, hard);
    apu_reset(snes->apu);
    dma_reset(snes->dma);
    ppu_reset(snes->ppu);
    input_reset(snes->input1);
    input_reset(snes->input2);
    cart_reset(snes->cart);
    if (snes->cart->type == 4 || snes->cart->type == 5) dsp1_reset();

    /* Power-on work memory is NOT zero on the real thing. The kart reads an
     * uninitialised $2E as its game mode and clamps the garbage to 2, which
     * is one player with the second already done; a zero fill makes that 0,
     * which is two players, and the driver select then waits forever for a
     * second player. snes9x fills with $55 ($2E = $5555 -> 2), so this does
     * too, and uninitialised reads behave like the reference. */
    if (hard) memset(snes->ram, 0x55, sizeof(snes->ram));

    snes->ramAdr = 0;
    snes->hPos = 0;
    snes->vPos = 0;
    snes->frames = 0;
    snes->cycles = 0;
    snes->syncCycle = 0;
    snes->apuCatchupCycles = 0.0;
    snes->hIrqEnabled = false;
    snes->vIrqEnabled = false;
    snes->nmiEnabled = false;
    snes->hTimer = 0x1ff;
    snes->vTimer = 0x1ff;
    snes->inNmi = false;
    snes->irqCondition = false;
    snes->inIrq = false;
    snes->inVblank = false;
    memset(snes->portAutoRead, 0, sizeof(snes->portAutoRead));
    snes->autoJoyRead = false;
    snes->autoJoyTimer = 0;
    snes->ppuLatch = false;
    snes->multiplyA = 0xff;             /* what the units hold at power-on */
    snes->multiplyResult = 0xfe01;
    snes->divideA = 0xffff;
    snes->divideResult = 0x101;
    snes->fastMem = false;
    snes->openBus = 0;
}

/* The order here is the format of a saved state; see src/state_native.c. */
void snes_handleState(Snes* snes, StateHandler* sh) {
    sh_handleBools(sh,
        &snes->palTiming, &snes->hIrqEnabled, &snes->vIrqEnabled, &snes->nmiEnabled,
        &snes->inNmi, &snes->irqCondition, &snes->inIrq, &snes->inVblank,
        &snes->autoJoyRead, &snes->ppuLatch, &snes->fastMem, NULL);
    sh_handleBytes(sh, &snes->multiplyA, &snes->openBus, NULL);
    sh_handleWords(sh,
        &snes->hPos, &snes->vPos, &snes->hTimer, &snes->vTimer,
        &snes->portAutoRead[0], &snes->portAutoRead[1],
        &snes->portAutoRead[2], &snes->portAutoRead[3],
        &snes->autoJoyTimer, &snes->multiplyResult,
        &snes->divideA, &snes->divideResult, NULL);
    sh_handleInts(sh, &snes->ramAdr, &snes->frames, NULL);
    sh_handleLongLongs(sh, &snes->cycles, &snes->syncCycle, NULL);
    sh_handleDoubles(sh, &snes->apuCatchupCycles, NULL);
    sh_handleByteArray(sh, snes->ram, 0x20000);
    cpu_handleState(snes->cpu, sh);
    dma_handleState(snes->dma, sh);
    ppu_handleState(snes->ppu, sh);
    apu_handleState(snes->apu, sh);
    input_handleState(snes->input1, sh);
    input_handleState(snes->input2, sh);
    cart_handleState(snes->cart, sh);
}

/* ---- the beam, and everything hanging off where it is ---- */

void snes_runFrame(Snes* snes) {
    while (snes->inVblank) cpu_runOpcode(snes->cpu);   /* out of the old frame */
    uint32_t frame = snes->frames;
    /* and on until vblank, or until the frame ends without one, which a
     * transfer long enough to swallow it can cause */
    while (!snes->inVblank && frame == snes->frames) cpu_runOpcode(snes->cpu);
    snes_catchupApu(snes);
}

void snes_runCycles(Snes* snes, int cycles) {
    /* Memory refresh stops the processor for 40 cycles once a line, a
     * little past the middle. */
    if (snes->hPos < 536 && snes->hPos + cycles >= 536) cycles += 40;
    for (int i = 0; i < cycles; i += 2) snes_runCycle(snes);
}

void snes_syncCycles(Snes* snes, bool start, int syncCycles) {
    if (start) {
        snes->syncCycle = snes->cycles;
        snes_runCycles(snes, syncCycles - (int)(snes->cycles % syncCycles));
    } else {
        snes_runCycles(snes, syncCycles -
                       (int)((snes->cycles - snes->syncCycle) % syncCycles));
    }
}

static void snes_runCycle(Snes* snes) {
    snes->apuCatchupCycles +=
        (snes->palTiming ? apuCyclesPerMasterPal : apuCyclesPerMaster) * 2.0;
    snes->cycles += 2;

    /* The timer interrupt fires the moment the beam first stands where both
     * armed timers point. This game never arms them. */
    bool condition = (snes->vIrqEnabled || snes->hIrqEnabled)
                  && (snes->vPos == snes->vTimer || !snes->vIrqEnabled)
                  && (snes->hPos == snes->hTimer * 4 || !snes->hIrqEnabled);
    if (!snes->irqCondition && condition) {
        snes->inIrq = true;
        cpu_setIrq(snes->cpu, true);
    }
    snes->irqCondition = condition;

    if (snes->hPos == 0) {
        /* the line's blanking is over, so this is where the line is judged */
        bool startingVblank = false;
        if (snes->vPos == 0) {
            snes->inVblank = false;
            snes->inNmi = false;
            snes->input2->scopeLatched = false;
            ppu_handleFrameStart(snes->ppu);
        } else if (snes->vPos == 225) {
            /* with overscan the picture runs on to line 240 */
            startingVblank = !ppu_checkOverscan(snes->ppu);
        } else if (snes->vPos == 240) {
            if (!snes->inVblank) startingVblank = true;
        }
        if (startingVblank) {
            ppu_handleVblank(snes->ppu);
            snes->inVblank = true;
            snes->inNmi = true;
            if (snes->autoJoyRead) {
                snes->autoJoyTimer = 4224;      /* starts a little later in truth */
                snes_doAutoJoypad(snes);
            }
            if (snes->nmiEnabled) cpu_nmi(snes->cpu);
        }
    } else if (snes->hPos == 16) {
        if (snes->vPos == 0) snes->dma->hdmaInitRequested = true;
    } else if (snes->hPos == 512) {
        /* halfway along the line, which suits more games than either end */
        if (!snes->inVblank && snes->vPos > 0) ppu_runLine(snes->ppu, snes->vPos);
    } else if (snes->hPos == 1104) {
        if (!snes->inVblank) snes->dma->hdmaRunRequested = true;
    }

    /* A light gun answers by latching the beam's position when the beam
     * passes where it is aimed. It needs $4201 bit 7, which this game never
     * sets, and it fires once a frame at most. */
    if (snes->input2->type == inputDeviceSuperScope && snes->ppuLatch
        && !snes->input2->scopeOffscreen && !snes->input2->scopeLatched
        && !snes->inVblank) {
        uint16_t targetV = snes->input2->scopeY + 1;     /* lines 1-224 show */
        uint16_t targetH = (snes->input2->scopeX + 22) * 4;
        if (snes->vPos == targetV && snes->hPos == targetH) {
            snes->ppu->hCount = snes->hPos / 4;
            snes->ppu->vCount = snes->vPos;
            snes->ppu->countersLatched = true;
            snes->input2->scopeLatched = true;
        }
    }

    if (snes->autoJoyTimer > 0) snes->autoJoyTimer -= 2;

    /* Walk the beam on. A line is 1364 cycles and a frame 262 lines, except
     * that without interlace one line of every odd frame is four cycles
     * short, and with it every other frame has a line more. The machine
     * that had PAL television draws 312 lines and stretches a line instead
     * of shortening one. */
    snes->hPos += 2;
    if (!snes->palTiming) {
        bool shortLine = snes->hPos == 1360 && snes->vPos == 240
                      && !snes->ppu->evenFrame && !snes->ppu->frameInterlace;
        if (shortLine || snes->hPos == 1364) {
            snes->hPos = 0;
            snes->vPos++;
            bool lastLine = (snes->vPos == 262 && (!snes->ppu->frameInterlace
                                                   || !snes->ppu->evenFrame))
                         || snes->vPos == 263;
            if (lastLine) { snes->vPos = 0; snes->frames++; }
        }
    } else {
        bool longLine = snes->hPos == 1364 && snes->vPos == 311
                     && !snes->ppu->evenFrame && snes->ppu->frameInterlace;
        if ((snes->hPos == 1364 && !longLine) || snes->hPos == 1368) {
            snes->hPos = 0;
            snes->vPos++;
            bool lastLine = (snes->vPos == 312 && (!snes->ppu->frameInterlace
                                                   || !snes->ppu->evenFrame))
                         || snes->vPos == 313;
            if (lastLine) { snes->vPos = 0; snes->frames++; }
        }
    }
}

/* Let the sound chip make up the time the machine has run ahead of it. It
 * runs whole instructions, so it can overshoot; the remainder is carried.
 * See the boundary rule in docs/SOUND_DRIVER.md. */
static void snes_catchupApu(Snes* snes) {
    int wanted = (int)snes->apuCatchupCycles;
    int ran = apu_runCycles(snes->apu, wanted);
    snes->apuCatchupCycles -= (double)ran;
}

/* The machine can read both controllers by itself at the start of vblank,
 * sixteen bits at a time, and leave them in $4218-$421F. Two wires come
 * off each port, which is how four controllers fit in two sockets. */
void snes_doAutoJoypad(Snes* snes) {
    memset(snes->portAutoRead, 0, sizeof(snes->portAutoRead));
    input_latch(snes->input1, true);
    input_latch(snes->input2, true);
    input_latch(snes->input1, false);
    input_latch(snes->input2, false);
    for (int i = 0; i < 16; i++) {
        uint8_t val = input_read(snes->input1);
        snes->portAutoRead[0] |= (uint16_t)((val & 1) << (15 - i));
        snes->portAutoRead[2] |= (uint16_t)(((val >> 1) & 1) << (15 - i));
        val = input_read(snes->input2);
        snes->portAutoRead[1] |= (uint16_t)((val & 1) << (15 - i));
        snes->portAutoRead[3] |= (uint16_t)(((val >> 1) & 1) << (15 - i));
    }
}

/* ---- the picture and sound bus at $2100-$21FF ---- */

uint8_t snes_readBBus(Snes* snes, uint8_t adr) {
    if (adr < 0x40) return ppu_read(snes->ppu, adr);
    if (adr < 0x80) {
        snes_catchupApu(snes);      /* the answer has to be as new as the asking */
        return snes->apu->outPorts[adr & 0x3];
    }
    if (adr == 0x80) {              /* work memory through its own window */
        uint8_t ret = snes->ram[snes->ramAdr++];
        snes->ramAdr &= 0x1ffff;
        return ret;
    }
    return snes->openBus;
}

void snes_writeBBus(Snes* snes, uint8_t adr, uint8_t val) {
    if (adr < 0x40) { ppu_write(snes->ppu, adr, val); return; }
    if (adr < 0x80) {
        snes_catchupApu(snes);
        snes->apu->inPorts[adr & 0x3] = val;
        return;
    }
    switch (adr) {
        case 0x80:
            snes->ram[snes->ramAdr++] = val;
            snes->ramAdr &= 0x1ffff;
            break;
        case 0x81: snes->ramAdr = (snes->ramAdr & 0x1ff00) | val; break;
        case 0x82: snes->ramAdr = (snes->ramAdr & 0x100ff) | (uint32_t)(val << 8); break;
        case 0x83: snes->ramAdr = (snes->ramAdr & 0x0ffff) | (uint32_t)((val & 1) << 16); break;
        default: break;
    }
}

/* ---- the processor's own registers at $4200-$421F ---- */

static uint8_t snes_readReg(Snes* snes, uint16_t adr) {
    switch (adr) {
        case 0x4210: {                      /* did a vblank interrupt happen */
            uint8_t val = 0x2;              /* and which processor is this */
            val |= (uint8_t)(snes->inNmi << 7);
            snes->inNmi = false;            /* reading it clears it */
            return val | (snes->openBus & 0x70);
        }
        case 0x4211: {                      /* did a timer interrupt happen */
            uint8_t val = (uint8_t)(snes->inIrq << 7);
            snes->inIrq = false;
            cpu_setIrq(snes->cpu, false);
            return val | (snes->openBus & 0x7f);
        }
        case 0x4212: {                      /* where the beam is, roughly */
            uint8_t val = (snes->autoJoyTimer > 0);
            val |= (uint8_t)((snes->hPos < 4 || snes->hPos >= 1096) << 6);
            val |= (uint8_t)(snes->inVblank << 7);
            return val | (snes->openBus & 0x3e);
        }
        case 0x4213: return (uint8_t)(snes->ppuLatch << 7);
        case 0x4214: return snes->divideResult & 0xff;
        case 0x4215: return snes->divideResult >> 8;
        case 0x4216: return snes->multiplyResult & 0xff;
        case 0x4217: return snes->multiplyResult >> 8;
        case 0x4218: case 0x421a: case 0x421c: case 0x421e:
            return snes->portAutoRead[(adr - 0x4218) / 2] & 0xff;
        case 0x4219: case 0x421b: case 0x421d: case 0x421f:
            return snes->portAutoRead[(adr - 0x4219) / 2] >> 8;
        default: return snes->openBus;
    }
}

static void snes_writeReg(Snes* snes, uint16_t adr, uint8_t val) {
    switch (adr) {
        case 0x4200:
            snes->autoJoyRead = val & 0x01;
            if (!snes->autoJoyRead) snes->autoJoyTimer = 0;
            snes->hIrqEnabled = val & 0x10;
            snes->vIrqEnabled = val & 0x20;
            if (!snes->hIrqEnabled && !snes->vIrqEnabled) {
                snes->inIrq = false;
                cpu_setIrq(snes->cpu, false);
            }
            /* arming the vblank interrupt while one is still standing sets
             * it off at once */
            if (!snes->nmiEnabled && (val & 0x80) && snes->inNmi) cpu_nmi(snes->cpu);
            snes->nmiEnabled = val & 0x80;
            break;
        case 0x4201:
            if (!(val & 0x80) && snes->ppuLatch) ppu_read(snes->ppu, 0x37);
            snes->ppuLatch = val & 0x80;
            break;
        case 0x4202: snes->multiplyA = val; break;
        case 0x4203: snes->multiplyResult = (uint16_t)(snes->multiplyA * val); break;
        case 0x4204: snes->divideA = (snes->divideA & 0xff00) | val; break;
        case 0x4205: snes->divideA = (snes->divideA & 0x00ff) | (uint16_t)(val << 8); break;
        case 0x4206:
            /* dividing by nothing leaves the dividend in the other unit */
            if (val == 0) {
                snes->divideResult = 0xffff;
                snes->multiplyResult = snes->divideA;
            } else {
                snes->divideResult = (uint16_t)(snes->divideA / val);
                snes->multiplyResult = (uint16_t)(snes->divideA % val);
            }
            break;
        case 0x4207: snes->hTimer = (snes->hTimer & 0x100) | val; break;
        case 0x4208: snes->hTimer = (snes->hTimer & 0x0ff) | (uint16_t)((val & 1) << 8); break;
        case 0x4209: snes->vTimer = (snes->vTimer & 0x100) | val; break;
        case 0x420a: snes->vTimer = (snes->vTimer & 0x0ff) | (uint16_t)((val & 1) << 8); break;
        case 0x420b: dma_startDma(snes->dma, val, false); break;
        case 0x420c: dma_startDma(snes->dma, val, true); break;
        case 0x420d: snes->fastMem = val & 0x01; break;
        default: break;
    }
}

/* ---- the memory map ---- */

static uint8_t snes_rread(Snes* snes, uint32_t adr) {
    uint8_t bank = adr >> 16;
    adr &= 0xffff;
    if (bank == 0x7e || bank == 0x7f)
        return snes->ram[((bank & 1) << 16) | adr];
    if (bank < 0x40 || (bank >= 0x80 && bank < 0xc0)) {
        if (adr < 0x2000) return snes->ram[adr];          /* the first pages, mirrored */
        if (adr >= 0x2100 && adr < 0x2200) return snes_readBBus(snes, adr & 0xff);
        if (adr == 0x4016) return input_read(snes->input1) | (snes->openBus & 0xfc);
        if (adr == 0x4017) return input_read(snes->input2) | (snes->openBus & 0xe0) | 0x1c;
        if (adr >= 0x4200 && adr < 0x4220) return snes_readReg(snes, adr);
        if (adr >= 0x4300 && adr < 0x4380) return dma_read(snes->dma, adr);
    }
    return cart_read(snes->cart, bank, adr);
}

uint8_t snes_read(Snes* snes, uint32_t adr) {
    uint8_t val = snes_rread(snes, adr);
    snes->openBus = val;     /* what the wires keep when nothing answers */
    return val;
}

void snes_write(Snes* snes, uint32_t adr, uint8_t val) {
    snes->openBus = val;
    uint8_t bank = adr >> 16;
    adr &= 0xffff;

    /* SMK_WATCH_WRAM=<offset in hex>: say who writes one byte of work
     * memory, with the address of the instruction that did it, in both
     * builds. Set it to 36 to find what moves the kart's game state. */
    {
        static long watch = -2;
        if (watch == -2) {
            const char* e = getenv("SMK_WATCH_WRAM");
            watch = e ? strtol(e, NULL, 16) : -1;
        }
        if (watch >= 0) {
            uint32_t off = (bank == 0x7e || bank == 0x7f)
                             ? (uint32_t)(((bank & 1) << 16) | adr)
                         : ((bank < 0x40 || (bank >= 0x80 && bank < 0xc0)) && adr < 0x2000)
                             ? adr : 0xFFFFFFFFu;
            if (off == (uint32_t)watch && snes->cpu)
                fprintf(stderr, "WRAM $%05lX <- %02X  pc=%02X:%04X\n",
                        watch, val, snes->cpu->k, snes->cpu->pc);
        }
    }

    if (bank == 0x7e || bank == 0x7f)
        snes->ram[((bank & 1) << 16) | adr] = val;
    if (bank < 0x40 || (bank >= 0x80 && bank < 0xc0)) {
        if (adr < 0x2000) snes->ram[adr] = val;
        if (adr >= 0x2100 && adr < 0x2200) snes_writeBBus(snes, adr & 0xff, val);
        if (adr == 0x4016) {
            input_latch(snes->input1, val & 1);
            input_latch(snes->input2, val & 1);
        }
        if (adr >= 0x4200 && adr < 0x4220) snes_writeReg(snes, adr, val);
        if (adr >= 0x4300 && adr < 0x4380) dma_write(snes->dma, adr, val);
    }
    cart_write(snes->cart, bank, adr, val);
}

/* How long the machine stands still for one access. The cartridge answers
 * in six cycles instead of eight only in the upper banks and only when
 * $420D says so, which this game never does. */
static int snes_getAccessTime(Snes* snes, uint32_t adr) {
    uint8_t bank = adr >> 16;
    adr &= 0xffff;
    if ((bank < 0x40 || (bank >= 0x80 && bank < 0xc0)) && adr < 0x8000) {
        if (adr < 0x2000 || adr >= 0x6000) return 8;
        if (adr < 0x4000 || adr >= 0x4200) return 6;
        return 12;                        /* $4000-$41FF, the slow corner */
    }
    return (snes->fastMem && bank >= 0x80) ? 6 : 8;
}

/* ---- what the emulated processor hangs on ---- */

void snes_cpuIdle(void* mem, bool waiting) {
    Snes* snes = (Snes*)mem;
    (void)waiting;
    dma_handleDma(snes->dma, 6);
    snes_runCycles(snes, 6);
}

uint8_t snes_cpuRead(void* mem, uint32_t adr) {
    Snes* snes = (Snes*)mem;
    int cycles = snes_getAccessTime(snes, adr);
    dma_handleDma(snes->dma, cycles);
    snes_runCycles(snes, cycles);
    return snes_read(snes, adr);
}

void snes_cpuWrite(void* mem, uint32_t adr, uint8_t val) {
    Snes* snes = (Snes*)mem;
    int cycles = snes_getAccessTime(snes, adr);
    dma_handleDma(snes->dma, cycles);
    snes_runCycles(snes, cycles);
    snes_write(snes, adr, val);
}

void snes_runCpuCycle(Snes* snes) { cpu_runOpcode(snes->cpu); }

void snes_runSpcCycle(Snes* snes) { spc_runOpcode(snes->apu->spc); }
