/* The game's own DMA, in place of the emulated one.
 *
 * Built instead of LakeSnes's snes/dma.c when SNESRECOMP_EMULATED_DMA is
 * OFF, which is the build that has no emulated 65816 either: there, no
 * machine clock is being kept, so a transfer takes no time and the cycle
 * bookkeeping of the emulator is not merely unnecessary but wrong -- it
 * let the PPU reload its OAM address in the middle of a sprite upload.
 *
 * The register layout below is the hardware's and is kept whole. What is
 * left out is what Mario Paint never asks for, measured over all 92 tour
 * scenarios and written down in docs/CHIP_USE.md:
 *
 *   general DMA   channel 0 only, modes 0 and 1, A->B, address increasing.
 *                 Destinations $2104 (sprites), $2118 (VRAM), $2122
 *                 (colours).
 *   HDMA          channels 1, 2 and 3, direct tables (never indirect),
 *                 modes 1 and 2. Channel 1 writes $2126 (the window edge),
 *                 channels 2 and 3 write $2110 and $210F (BG2 scroll).
 *
 * Anything outside that still works -- the code below is general -- but it
 * says so once on stderr, because a game asking for something the
 * measurement never saw is worth knowing about rather than silently
 * handling.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "dma.h"
#include "snes.h"
#include "statehandler.h"

/* Which B-bus address each byte of a transfer goes to, per mode, and how
 * many bytes one HDMA transfer is. Hardware layout; not a choice. */
static const int bAdrOffsets[8][4] = {
    {0, 0, 0, 0},
    {0, 1, 0, 1},
    {0, 0, 0, 0},
    {0, 0, 1, 1},
    {0, 1, 2, 3},
    {0, 1, 0, 1},
    {0, 0, 0, 0},
    {0, 0, 1, 1},
};

static const int transferLength[8] = {1, 2, 2, 4, 4, 4, 2, 4};

bool g_dma_atomic = false;   /* kept for the shared bus.c; always true here */

static void note_once(const char *what, int channel, unsigned value) {
    static char seen[64];
    unsigned key = (unsigned)(what[0] + channel * 7 + value * 13) % sizeof seen;
    if (seen[key]) return;
    seen[key] = 1;
    fprintf(stderr, "[DMA] buiten de gemeten set: %s (kanaal %d, waarde %02X)\n",
            what, channel, value);
}

/* ---- creation and reset ---- */

Dma *dma_init(Snes *snes) {
    Dma *dma = (Dma *)calloc(1, sizeof(Dma));
    dma->snes = snes;
    return dma;
}

void dma_free(Dma *dma) {
    free(dma);
}

void dma_reset(Dma *dma) {
    for (int i = 0; i < 8; i++) {
        DmaChannel *c = &dma->channel[i];
        c->bAdr = 0xff;
        c->aAdr = 0xffff;
        c->aBank = 0xff;
        c->size = 0xffff;
        c->indBank = 0xff;
        c->tableAdr = 0xffff;
        c->repCount = 0xff;
        c->unusedByte = 0xff;
        c->dmaActive = false;
        c->hdmaActive = false;
        c->mode = 7;
        c->fixed = true;
        c->decrement = true;
        c->indirect = true;
        c->fromB = true;
        c->unusedBit = true;
        c->doTransfer = false;
        c->terminated = false;
    }
    dma->dmaState = 0;
    dma->hdmaInitRequested = false;
    dma->hdmaRunRequested = false;
}

void dma_handleState(Dma *dma, StateHandler *sh) {
    for (int i = 0; i < 8; i++) {
        DmaChannel *c = &dma->channel[i];
        sh_handleBytes(sh, &c->bAdr, &c->aBank, &c->indBank, &c->repCount, &c->unusedByte, &c->mode, NULL);
        sh_handleWords(sh, &c->aAdr, &c->size, &c->tableAdr, NULL);
        sh_handleBools(sh, &c->dmaActive, &c->hdmaActive, &c->fixed, &c->decrement,
                       &c->indirect, &c->fromB, &c->unusedBit, &c->doTransfer, &c->terminated, NULL);
    }
    sh_handleBytes(sh, &dma->dmaState, NULL);
    sh_handleBools(sh, &dma->hdmaInitRequested, &dma->hdmaRunRequested, NULL);
}

/* ---- the registers ($4300-$437F) ---- */

uint8_t dma_read(Dma *dma, uint16_t adr) {
    DmaChannel *c = &dma->channel[(adr & 0x70) >> 4];
    switch (adr & 0xf) {
        case 0x0: return (uint8_t)(c->mode | (c->fixed << 3) | (c->decrement << 4)
                                   | (c->unusedBit << 5) | (c->indirect << 6) | (c->fromB << 7));
        case 0x1: return c->bAdr;
        case 0x2: return (uint8_t)(c->aAdr & 0xff);
        case 0x3: return (uint8_t)(c->aAdr >> 8);
        case 0x4: return c->aBank;
        case 0x5: return (uint8_t)(c->size & 0xff);
        case 0x6: return (uint8_t)(c->size >> 8);
        case 0x7: return c->indBank;
        case 0x8: return (uint8_t)(c->tableAdr & 0xff);
        case 0x9: return (uint8_t)(c->tableAdr >> 8);
        case 0xa: return c->repCount;
        case 0xb:
        case 0xf: return c->unusedByte;
        default:  return dma->snes->openBus;
    }
}

void dma_write(Dma *dma, uint16_t adr, uint8_t val) {
    int ch = (adr & 0x70) >> 4;
    DmaChannel *c = &dma->channel[ch];
    switch (adr & 0xf) {
        case 0x0:
            c->mode = val & 0x7;
            c->fixed = val & 0x8;
            c->decrement = val & 0x10;
            c->unusedBit = val & 0x20;
            c->indirect = val & 0x40;
            c->fromB = val & 0x80;
            if (c->fromB) note_once("overdracht van de B-bus naar het geheugen", ch, val);
            if (c->decrement) note_once("adres omlaag", ch, val);
            if (c->indirect) note_once("indirecte HDMA-tabel", ch, val);
            break;
        case 0x1: c->bAdr = val; break;
        case 0x2: c->aAdr = (uint16_t)((c->aAdr & 0xff00) | val); break;
        case 0x3: c->aAdr = (uint16_t)((c->aAdr & 0x00ff) | (val << 8)); break;
        case 0x4: c->aBank = val; break;
        case 0x5: c->size = (uint16_t)((c->size & 0xff00) | val); break;
        case 0x6: c->size = (uint16_t)((c->size & 0x00ff) | (val << 8)); break;
        case 0x7: c->indBank = val; break;
        case 0x8: c->tableAdr = (uint16_t)((c->tableAdr & 0xff00) | val); break;
        case 0x9: c->tableAdr = (uint16_t)((c->tableAdr & 0x00ff) | (val << 8)); break;
        case 0xa: c->repCount = val; break;
        case 0xb:
        case 0xf: c->unusedByte = val; break;
        default:  break;
    }
}

/* ---- one byte across the two buses ---- */

static void transfer_byte(Dma *dma, uint16_t aAdr, uint8_t aBank, uint8_t bAdr, bool fromB) {
    /* $2180 on the B bus while the A bus is in RAM reads open bus, and the
     * A bus cannot reach the B bus or the DMA registers themselves. Both
     * are the bus's doing, not the DMA's, so they stay. */
    bool validB = !(bAdr == 0x80 && (aBank == 0x7e || aBank == 0x7f
                    || ((aBank < 0x40 || (aBank >= 0x80 && aBank < 0xc0)) && aAdr < 0x2000)));
    bool validA = !((aBank < 0x40 || (aBank >= 0x80 && aBank < 0xc0))
                    && (aAdr == 0x420b || aAdr == 0x420c
                        || (aAdr >= 0x4300 && aAdr < 0x4380)
                        || (aAdr >= 0x2100 && aAdr < 0x2200)));
    if (fromB) {
        uint8_t val = validB ? snes_readBBus(dma->snes, bAdr) : dma->snes->openBus;
        if (validA) snes_write(dma->snes, ((uint32_t)aBank << 16) | aAdr, val);
    } else {
        uint8_t val = validA ? snes_read(dma->snes, ((uint32_t)aBank << 16) | aAdr) : dma->snes->openBus;
        if (validB) snes_writeBBus(dma->snes, bAdr, val);
    }
}

/* ---- general DMA: the whole block at once ---- */

static void do_dma(Dma *dma) {
    if (dma->hdmaInitRequested) { dma->hdmaInitRequested = false; dma_hdmaInitFrame(dma); }
    if (dma->hdmaRunRequested) { dma->hdmaRunRequested = false; dma_hdmaRunLine(dma); }
    for (int i = 0; i < 8; i++) {
        DmaChannel *c = &dma->channel[i];
        if (!c->dmaActive) continue;
        if (i != 0) note_once("algemene DMA op een ander kanaal dan 0", i, c->mode);
        if (c->mode > 1) note_once("algemene DMA in een andere modus dan 0 of 1", i, c->mode);
        int offIndex = 0;
        while (c->dmaActive) {
            transfer_byte(dma, c->aAdr, c->aBank,
                          (uint8_t)(c->bAdr + bAdrOffsets[c->mode][offIndex++]), c->fromB);
            offIndex &= 3;
            if (!c->fixed) c->aAdr = (uint16_t)(c->aAdr + (c->decrement ? -1 : 1));
            if (--c->size == 0) c->dmaActive = false;
        }
    }
}

/* ---- HDMA: once at the top of the frame, then once a line ---- */

void dma_hdmaInitFrame(Dma *dma) {
    dma->hdmaInitRequested = false;
    bool any = false;
    for (int i = 0; i < 8; i++) {
        if (dma->channel[i].hdmaActive) any = true;
        dma->channel[i].doTransfer = false;
        dma->channel[i].terminated = false;
    }
    if (!any) return;
    for (int i = 0; i < 8; i++) {
        DmaChannel *c = &dma->channel[i];
        if (!c->hdmaActive) continue;
        c->dmaActive = false;                      /* HDMA ends any transfer */
        c->tableAdr = c->aAdr;
        c->repCount = snes_read(dma->snes, ((uint32_t)c->aBank << 16) | c->tableAdr++);
        if (c->repCount == 0) c->terminated = true;
        if (c->indirect) {
            c->size = snes_read(dma->snes, ((uint32_t)c->aBank << 16) | c->tableAdr++);
            c->size |= (uint16_t)(snes_read(dma->snes, ((uint32_t)c->aBank << 16) | c->tableAdr++) << 8);
        }
        c->doTransfer = true;
    }
}

void dma_hdmaRunLine(Dma *dma) {
    dma->hdmaRunRequested = false;
    bool any = false;
    int lastActive = 0;
    for (int i = 0; i < 8; i++) {
        if (dma->channel[i].hdmaActive) {
            any = true;
            if (!dma->channel[i].terminated) lastActive = i;
        }
    }
    if (!any) return;

    for (int i = 0; i < 8; i++) {                  /* the line's writes */
        DmaChannel *c = &dma->channel[i];
        if (!c->hdmaActive) continue;
        c->dmaActive = false;
        if (c->terminated || !c->doTransfer) continue;
        for (int j = 0; j < transferLength[c->mode]; j++) {
            if (c->indirect)
                transfer_byte(dma, c->size++, c->indBank,
                              (uint8_t)(c->bAdr + bAdrOffsets[c->mode][j]), c->fromB);
            else
                transfer_byte(dma, c->tableAdr++, c->aBank,
                              (uint8_t)(c->bAdr + bAdrOffsets[c->mode][j]), c->fromB);
        }
    }

    for (int i = 0; i < 8; i++) {                  /* then the table walk */
        DmaChannel *c = &dma->channel[i];
        if (!c->hdmaActive || c->terminated) continue;
        c->repCount--;
        c->doTransfer = c->repCount & 0x80;
        uint8_t next = snes_read(dma->snes, ((uint32_t)c->aBank << 16) | c->tableAdr);
        if ((c->repCount & 0x7f) == 0) {
            c->repCount = next;
            c->tableAdr++;
            if (c->indirect) {
                if (c->repCount == 0 && i == lastActive) {
                    c->size = 0;                   /* last channel: low byte is 0 */
                } else {
                    c->size = snes_read(dma->snes, ((uint32_t)c->aBank << 16) | c->tableAdr++);
                }
                c->size |= (uint16_t)(snes_read(dma->snes, ((uint32_t)c->aBank << 16) | c->tableAdr++) << 8);
            }
            if (c->repCount == 0) c->terminated = true;
            c->doTransfer = true;
        }
    }
}

/* ---- what the bus calls ---- */

void dma_handleDma(Dma *dma, int cpuCycles) {
    (void)cpuCycles;
    if (dma->hdmaInitRequested && dma->dmaState != 2) dma_hdmaInitFrame(dma);
    if (dma->hdmaRunRequested && dma->dmaState != 2) dma_hdmaRunLine(dma);
    if (dma->dmaState == 1) {       /* $420B is written: armed, runs next call */
        dma->dmaState = 2;
        return;
    }
    if (dma->dmaState == 2) {
        do_dma(dma);
        dma->dmaState = 0;
    }
}

void dma_startDma(Dma *dma, uint8_t val, bool hdma) {
    for (int i = 0; i < 8; i++) {
        if (hdma) dma->channel[i].hdmaActive = val & (1 << i);
        else      dma->channel[i].dmaActive = val & (1 << i);
    }
    if (!hdma) dma->dmaState = val != 0 ? 1 : 0;
}
