/* The sound chip's shell: its clock, its three timers, and the letterbox
 * between the two processors.
 *
 * This is not the chip's processor -- that is the driver being translated
 * routine by routine in spc_driver.c -- but everything around it. It is a
 * small thing, and nearly all of it is hardware definition rather than
 * choice: the 64 bytes of boot rom are the chip's own, the dividers are
 * 128 cycles for the first two timers and 16 for the third, and the mixer
 * is stepped every 32 cycles. Those are not ours to pick.
 *
 * What this driver actually asks of it was measured over the music, letters
 * and gnat scenarios:
 *
 *   $F2/$F3  mixer address and value   877140 writes   the bulk of the work
 *   $F4-$F7  the four ports both ways  400268 writes
 *   $FD      timer 0's counter        4505969 reads    the driver's heartbeat
 *   $F1      timers on, ports cleared      20 writes
 *   $FA      timer 0's target               3 writes
 *
 * Timer 1 and timer 2 are never switched on, the two free bytes at $F8/$F9
 * are never touched, and neither is the test register at $F0. All three
 * timers are here anyway -- they cost ten lines -- but a timer coming on
 * that the driver has never used would mean something is wrong with that
 * measurement, so it says so once.
 *
 * Reads of $F1 and $FA in that table are not the driver asking anything:
 * a store on this processor reads its destination before it writes it, so
 * every write to a write-only register brings a read along. That is why
 * their counts match.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "apu.h"
#include "snes.h"
#include "spc.h"
#include "dsp.h"
#include "statehandler.h"

/* The chip's own boot rom, which hands the uploaded driver control. It is
 * mapped over the top page until the driver switches it off through $F1,
 * and it is the chip's content, so these are its bytes exactly. */
static const uint8_t bootRom[0x40] = {
  0xcd, 0xef, 0xbd, 0xe8, 0x00, 0xc6, 0x1d, 0xd0, 0xfc, 0x8f, 0xaa, 0xf4, 0x8f, 0xbb, 0xf5, 0x78,
  0xcc, 0xf4, 0xd0, 0xfb, 0x2f, 0x19, 0xeb, 0xf4, 0xd0, 0xfc, 0x7e, 0xf4, 0xd0, 0x0b, 0xe4, 0xf5,
  0xcb, 0xf4, 0xd7, 0x00, 0xfc, 0xd0, 0xf3, 0xab, 0x01, 0x10, 0xef, 0x7e, 0xf4, 0x10, 0xeb, 0xba,
  0xf6, 0xda, 0x00, 0xba, 0xf4, 0xc4, 0xf4, 0xdd, 0x5d, 0xd0, 0xdb, 0x1f, 0x00, 0x00, 0xc0, 0xff
};

/* Said once, for something the measurement says never happens. */
static void note_once(const char *what) {
    static const char *said[4];
    static int n;
    for (int i = 0; i < n; i++) if (said[i] == what) return;
    if (n < 4) said[n++] = what;
    fprintf(stderr, "apu: %s\n", what);
}

static void apu_cycle(Apu* apu);

Apu* apu_init(Snes* snes) {
    /* calloc, not malloc: the 64 KiB of sound memory is read before anything
     * writes it if a reset is ever skipped, and heap contents there are the
     * same class of bug that was found three times over in this tree. */
    Apu* apu = calloc(1, sizeof(Apu));
    apu->snes = snes;
    apu->spc = spc_init(apu, apu_spcRead, apu_spcWrite, apu_spcIdle);
    apu->dsp = dsp_init(apu);
    return apu;
}

void apu_free(Apu* apu) {
    spc_free(apu->spc);
    dsp_free(apu->dsp);
    free(apu);
}

void apu_reset(Apu* apu) {
    spc_reset(apu->spc, true);
    dsp_reset(apu->dsp);
    memset(apu->ram, 0, sizeof(apu->ram));
    apu->dspAdr = 0;
    apu->romReadable = true;          /* the boot rom is back over the top page */
    apu->cycles = 0;
    memset(apu->inPorts, 0, sizeof(apu->inPorts));
    memset(apu->outPorts, 0, sizeof(apu->outPorts));
    memset(apu->timer, 0, sizeof(apu->timer));
}

/* The order here is the order the bytes land in a saved state, and F5 and
 * F8 write one to disk, so it stays as it is. */
void apu_handleState(Apu* apu, StateHandler* sh) {
    sh_handleBools(sh, &apu->romReadable, NULL);
    sh_handleBytes(sh,
        &apu->dspAdr,
        &apu->inPorts[0], &apu->inPorts[1], &apu->inPorts[2],
        &apu->inPorts[3], &apu->inPorts[4], &apu->inPorts[5],
        &apu->outPorts[0], &apu->outPorts[1], &apu->outPorts[2], &apu->outPorts[3],
        NULL);
    sh_handleInts(sh, &apu->cycles, NULL);
    for (int i = 0; i < 3; i++) {
        sh_handleBools(sh, &apu->timer[i].enabled, NULL);
        sh_handleBytes(sh, &apu->timer[i].cycles, &apu->timer[i].divider,
                           &apu->timer[i].target, &apu->timer[i].counter, NULL);
    }
    sh_handleByteArray(sh, apu->ram, 0x10000);
    spc_handleState(apu->spc, sh);
    dsp_handleState(apu->dsp, sh);
}

/* Run the sound chip until it has covered the time the main processor has
 * already spent. It runs whole instructions, so it can overshoot -- and
 * that matters more than it looks: between two instructions is the only
 * moment the main processor gets to write a port, which is what the
 * driver's double read of $00F4+X is built to catch. A translated routine
 * counts as one instruction here, so a routine that talks to the other
 * processor has to be registered in pieces. docs/SOUND_DRIVER.md calls that
 * the boundary rule; this loop is why it exists. */
int apu_runCycles(Apu* apu, int wantedCycles) {
    int ran = 0;
    uint32_t mark = apu->cycles;
    while (ran < wantedCycles) {
        spc_runOpcode(apu->spc);
        ran += (int)(apu->cycles - mark);
        mark = apu->cycles;
    }
    return ran;
}

/* Every access and every idle of the chip is one of these, which is what
 * makes the chip's clock the same clock the mixer and the timers run on. */
unsigned long g_spc_tick_count;

void apu_cycle(Apu* apu) {
    g_spc_tick_count++;

    if ((apu->cycles & 0x1f) == 0) dsp_cycle(apu->dsp);   /* the mixer, every 32 */

    for (int i = 0; i < 3; i++) {
        Timer* t = &apu->timer[i];
        if (t->cycles == 0) {
            t->cycles = (i == 2) ? 16 : 128;              /* the third runs eight times faster */
            if (t->enabled && ++t->divider == t->target) {
                t->divider = 0;
                t->counter = (uint8_t)((t->counter + 1) & 0x0f);
            }
        }
        t->cycles--;
    }

    apu->cycles++;
}

uint8_t apu_read(Apu* apu, uint16_t adr) {
    switch (adr) {
        case 0xf0:                                        /* write-only */
        case 0xf1:
        case 0xfa:
        case 0xfb:
        case 0xfc:
            return 0;
        case 0xf2:
            return apu->dspAdr;
        case 0xf3:
            return dsp_read(apu->dsp, (uint8_t)(apu->dspAdr & 0x7f));
        case 0xf4: case 0xf5: case 0xf6: case 0xf7:       /* what the other side wrote */
        case 0xf8: case 0xf9:                             /* two bytes of plain memory */
            return apu->inPorts[adr - 0xf4];
        case 0xfd: case 0xfe: case 0xff: {                /* reading a counter clears it */
            uint8_t count = apu->timer[adr - 0xfd].counter;
            apu->timer[adr - 0xfd].counter = 0;
            return count;
        }
        default:
            break;
    }
    if (apu->romReadable && adr >= 0xffc0) return bootRom[adr - 0xffc0];
    return apu->ram[adr];
}

void apu_write(Apu* apu, uint16_t adr, uint8_t val) {
    switch (adr) {
        case 0xf0:
            note_once("er is naar het testregister $F0 geschreven, en deze"
                      " driver doet dat nooit");
            break;
        case 0xf1:
            for (int i = 0; i < 3; i++) {
                bool on = (val & (1 << i)) != 0;
                if (on && !apu->timer[i].enabled) {        /* switching on starts it over */
                    apu->timer[i].divider = 0;
                    apu->timer[i].counter = 0;
                    if (i != 0)
                        note_once("timer 1 of 2 is aangezet, en volgens de meting"
                                  " gebruikt deze driver alleen timer 0");
                }
                apu->timer[i].enabled = on;
            }
            if (val & 0x10) { apu->inPorts[0] = 0; apu->inPorts[1] = 0; }
            if (val & 0x20) { apu->inPorts[2] = 0; apu->inPorts[3] = 0; }
            apu->romReadable = (val & 0x80) != 0;
            break;
        case 0xf2:
            apu->dspAdr = val;
            break;
        case 0xf3:
            if (apu->dspAdr < 0x80) dsp_write(apu->dsp, apu->dspAdr, val);
            break;
        case 0xf4: case 0xf5: case 0xf6: case 0xf7:
            apu->outPorts[adr - 0xf4] = val;
            /* SNESRECOMP_APU_PORTS=<file>: every answer the chip puts on a
             * port, with its own clock beside it. The main processor reads
             * these, so a translated driver routine that writes one a few
             * cycles early shows up here and nowhere else. */
            {
                static FILE *log;
                static int tried;
                if (!tried) {
                    const char *path = getenv("SNESRECOMP_APU_PORTS");
                    tried = 1;
                    if (path && *path) log = fopen(path, "w");
                }
                if (log) fprintf(log, "%lu %04X %02X\n", g_spc_tick_count, adr, val);
            }
            break;
        case 0xf8: case 0xf9:
            apu->inPorts[adr - 0xf4] = val;
            break;
        case 0xfa: case 0xfb: case 0xfc:
            apu->timer[adr - 0xfa].target = val;
            break;
        default:
            break;
    }
    apu->ram[adr] = val;         /* the registers sit over memory that keeps the value */
}


uint8_t apu_spcRead(void* mem, uint16_t adr) {
    Apu* apu = (Apu*)mem;
    apu_cycle(apu);              /* the cycle is spent, then the access happens */
    return apu_read(apu, adr);
}

void apu_spcWrite(void* mem, uint16_t adr, uint8_t val) {
    Apu* apu = (Apu*)mem;
    apu_cycle(apu);
    apu_write(apu, adr, val);
}

void apu_spcIdle(void* mem, bool waiting) {
    (void)waiting;
    apu_cycle((Apu*)mem);
}
