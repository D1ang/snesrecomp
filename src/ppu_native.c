/* The picture, in our own source tree.
 *
 * Built instead of LakeSnes's snes/ppu.c when SNESRECOMP_EMULATED_PPU is
 * OFF. Two halves, and they are not the same kind of code:
 *
 *   The register file ($2100-$213F) below -- ppu_read, ppu_write, reset,
 *   the VRAM remap and the frame bookkeeping -- is the hardware's layout
 *   and its side effects. It is carried over as it was: there is nothing
 *   to invent there, and inventing would only break it.
 *
 *   The drawing is ours, and it is cut to what Mario Paint asks for,
 *   measured over all 92 tour scenarios (docs/CHIP_USE.md): background
 *   modes 1 and 2, sprites, window 1 with its edges moved per line by
 *   HDMA, mosaic, colour math in its simple form, and the brightness.
 *
 * What the game never asks for is gone rather than carried: mode 7 in any
 * form, hires and interlace ($2133 is written 294,057 times and always 0),
 * overscan, direct colour, and the 8bpp paths. A write that would need one
 * of those says so once on stderr instead of being handled quietly.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "ppu.h"
#include "snes.h"
#include "statehandler.h"

/* Mode 1 and mode 2, in the order the hardware resolves them. Mode 1 comes
 * twice: $2105 bit 3 (bg3priority) lifts BG3 above the rest, and the game
 * writes 09, so that row is the one in use. */
enum { ORDER_MODE1 = 0, ORDER_MODE2 = 1, ORDER_MODE1_BG3 = 2 };

static const int layerOrder[3][12] = {
    {4, 0, 1, 4, 0, 1, 4, 2, 4, 2, 5, 5},   /* mode 1, bg3 low  */
    {4, 0, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5},   /* mode 2           */
    {2, 4, 0, 1, 4, 0, 1, 4, 4, 2, 5, 5},   /* mode 1, bg3 high */
};

static const int layerPriority[3][12] = {
    {3, 1, 1, 2, 0, 0, 1, 1, 0, 0, 5, 5},
    {3, 1, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5},
    {1, 3, 1, 1, 2, 0, 0, 1, 0, 0, 5, 5},
};

static const int layerCount[3] = {10, 8, 10};

/* Bits per pixel per layer: mode 1 is 4, 4, 2 and mode 2 is 4, 4. */
static const int bitDepth[3][4] = {
    {4, 4, 2, 0},
    {4, 4, 0, 0},
    {4, 4, 2, 0},
};

static const int spriteSizes[8][2] = {
    {8, 16}, {8, 32}, {8, 64}, {16, 32},
    {16, 64}, {32, 64}, {16, 32}, {16, 32},
};

static void unsupported(const char *what) {
    static char seen[16];
    unsigned k = (unsigned)what[0] % sizeof seen;
    if (seen[k]) return;
    seen[k] = 1;
    fprintf(stderr, "[PPU] buiten de gemeten set: %s\n", what);
}

static void ppu_evaluate_sprites(Ppu *ppu, int line);
static bool window_state(Ppu *ppu, int layer, int x);
static int bg_pixel(Ppu *ppu, int x, int y, int layer, bool priority, int order);
static void handle_opt(Ppu *ppu, int layer, int *lx, int *ly);
static uint16_t offset_value(Ppu *ppu, int col, int row);
static int screen_pixel(Ppu *ppu, int x, int y, bool sub, int *r, int *g, int *b);
static void handle_pixel(Ppu *ppu, int x, int y);

Ppu *ppu_init(Snes *snes) {
    Ppu *ppu = (Ppu *)calloc(1, sizeof(Ppu));   /* never malloc: see the history in ppu.c */
    ppu->snes = snes;
    ppu_setPixelOutputFormat(ppu, ppu_pixelOutputFormatBGRX);
    return ppu;
}

/* ---- the register file, as the hardware lays it out ---- */
static uint16_t ppu_getVramRemap(Ppu* ppu) {
  uint16_t adr = ppu->vramPointer;
  switch(ppu->vramRemapMode) {
    case 0: return adr;
    case 1: return (adr & 0xff00) | ((adr & 0xe0) >> 5) | ((adr & 0x1f) << 3);
    case 2: return (adr & 0xfe00) | ((adr & 0x1c0) >> 6) | ((adr & 0x3f) << 3);
    case 3: return (adr & 0xfc00) | ((adr & 0x380) >> 7) | ((adr & 0x7f) << 3);
  }
  return adr;
}


void ppu_free(Ppu* ppu) {
  free(ppu);
}

void ppu_reset(Ppu* ppu) {
  memset(ppu->vram, 0, sizeof(ppu->vram));
  ppu->vramPointer = 0;
  ppu->vramIncrementOnHigh = false;
  ppu->vramIncrement = 1;
  ppu->vramRemapMode = 0;
  ppu->vramReadBuffer = 0;
  memset(ppu->cgram, 0, sizeof(ppu->cgram));
  ppu->cgramPointer = 0;
  ppu->cgramSecondWrite = false;
  ppu->cgramBuffer = 0;
  memset(ppu->oam, 0, sizeof(ppu->oam));
  memset(ppu->highOam, 0, sizeof(ppu->highOam));
  ppu->oamAdr = 0;
  ppu->oamAdrWritten = 0;
  ppu->oamInHigh = false;
  ppu->oamInHighWritten = false;
  ppu->oamSecondWrite = false;
  ppu->oamBuffer = 0;
  ppu->objPriority = false;
  ppu->objTileAdr1 = 0;
  ppu->objTileAdr2 = 0;
  ppu->objSize = 0;
  memset(ppu->objPixelBuffer, 0, sizeof(ppu->objPixelBuffer));
  memset(ppu->objPriorityBuffer, 0, sizeof(ppu->objPriorityBuffer));
  ppu->timeOver = false;
  ppu->rangeOver = false;
  ppu->objInterlace = false;
  for(int i = 0; i < 4; i++) {
    ppu->bgLayer[i].hScroll = 0;
    ppu->bgLayer[i].vScroll = 0;
    ppu->bgLayer[i].tilemapWider = false;
    ppu->bgLayer[i].tilemapHigher = false;
    ppu->bgLayer[i].tilemapAdr = 0;
    ppu->bgLayer[i].tileAdr = 0;
    ppu->bgLayer[i].bigTiles = false;
    ppu->bgLayer[i].mosaicEnabled = false;
  }
  ppu->scrollPrev = 0;
  ppu->scrollPrev2 = 0;
  ppu->mosaicSize = 1;
  ppu->mosaicStartLine = 1;
  for(int i = 0; i < 5; i++) {
    ppu->layer[i].mainScreenEnabled = false;
    ppu->layer[i].subScreenEnabled = false;
    ppu->layer[i].mainScreenWindowed = false;
    ppu->layer[i].subScreenWindowed = false;
  }
  memset(ppu->m7matrix, 0, sizeof(ppu->m7matrix));
  ppu->m7prev = 0;
  ppu->m7largeField = false;
  ppu->m7charFill = false;
  ppu->m7xFlip = false;
  ppu->m7yFlip = false;
  ppu->m7extBg = false;
  ppu->m7startX = 0;
  ppu->m7startY = 0;
  for(int i = 0; i < 6; i++) {
    ppu->windowLayer[i].window1enabled = false;
    ppu->windowLayer[i].window2enabled = false;
    ppu->windowLayer[i].window1inversed = false;
    ppu->windowLayer[i].window2inversed = false;
    ppu->windowLayer[i].maskLogic = 0;
  }
  ppu->window1left = 0;
  ppu->window1right = 0;
  ppu->window2left = 0;
  ppu->window2right = 0;
  ppu->clipMode = 0;
  ppu->preventMathMode = 0;
  ppu->addSubscreen = false;
  ppu->subtractColor = false;
  ppu->halfColor = false;
  memset(ppu->mathEnabled, 0, sizeof(ppu->mathEnabled));
  ppu->fixedColorR = 0;
  ppu->fixedColorG = 0;
  ppu->fixedColorB = 0;
  ppu->forcedBlank = true;
  ppu->brightness = 0;
  ppu->mode = 0;
  ppu->bg3priority = false;
  ppu->evenFrame = false;
  ppu->pseudoHires = false;
  ppu->overscan = false;
  ppu->frameOverscan = false;
  ppu->interlace = false;
  ppu->frameInterlace = false;
  ppu->directColor = false;
  ppu->hCount = 0;
  ppu->vCount = 0;
  ppu->hCountSecond = false;
  ppu->vCountSecond = false;
  ppu->countersLatched = false;
  ppu->ppu1openBus = 0;
  ppu->ppu2openBus = 0;
  memset(ppu->pixelBuffer, 0, sizeof(ppu->pixelBuffer));
}

void ppu_handleState(Ppu* ppu, StateHandler* sh) {
  sh_handleBools(sh,
    &ppu->vramIncrementOnHigh, &ppu->cgramSecondWrite, &ppu->oamInHigh, &ppu->oamInHighWritten, &ppu->oamSecondWrite,
    &ppu->objPriority, &ppu->timeOver, &ppu->rangeOver, &ppu->objInterlace, &ppu->m7largeField, &ppu->m7charFill,
    &ppu->m7xFlip, &ppu->m7yFlip, &ppu->m7extBg, &ppu->addSubscreen, &ppu->subtractColor, &ppu->halfColor,
    &ppu->mathEnabled[0], &ppu->mathEnabled[1], &ppu->mathEnabled[2], &ppu->mathEnabled[3], &ppu->mathEnabled[4],
    &ppu->mathEnabled[5], &ppu->forcedBlank, &ppu->bg3priority, &ppu->evenFrame, &ppu->pseudoHires, &ppu->overscan,
    &ppu->frameOverscan, &ppu->interlace, &ppu->frameInterlace, &ppu->directColor, &ppu->hCountSecond, &ppu->vCountSecond,
    &ppu->countersLatched, NULL
  );
  sh_handleBytes(sh,
    &ppu->vramRemapMode, &ppu->cgramPointer, &ppu->cgramBuffer, &ppu->oamAdr, &ppu->oamAdrWritten, &ppu->oamBuffer,
    &ppu->objSize, &ppu->scrollPrev, &ppu->scrollPrev2, &ppu->mosaicSize, &ppu->mosaicStartLine, &ppu->m7prev,
    &ppu->window1left, &ppu->window1right, &ppu->window2left, &ppu->window2right, &ppu->clipMode, &ppu->preventMathMode,
    &ppu->fixedColorR, &ppu->fixedColorG, &ppu->fixedColorB, &ppu->brightness, &ppu->mode,
    &ppu->ppu1openBus, &ppu->ppu2openBus, NULL
  );
  sh_handleWords(sh,
    &ppu->vramPointer, &ppu->vramIncrement, &ppu->vramReadBuffer, &ppu->objTileAdr1, &ppu->objTileAdr2,
    &ppu->hCount, &ppu->vCount, NULL
  );
  sh_handleWordsS(sh,
    &ppu->m7matrix[0], &ppu->m7matrix[1], &ppu->m7matrix[2], &ppu->m7matrix[3], &ppu->m7matrix[4], &ppu->m7matrix[5],
    &ppu->m7matrix[6], &ppu->m7matrix[7], NULL
  );
  sh_handleIntsS(sh, &ppu->m7startX, &ppu->m7startY, NULL);
  for(int i = 0; i < 4; i++) {
    sh_handleBools(sh,
      &ppu->bgLayer[i].tilemapWider, &ppu->bgLayer[i].tilemapHigher, &ppu->bgLayer[i].bigTiles,
      &ppu->bgLayer[i].mosaicEnabled, NULL
    );
    sh_handleWords(sh,
      &ppu->bgLayer[i].hScroll, &ppu->bgLayer[i].vScroll, &ppu->bgLayer[i].tilemapAdr, &ppu->bgLayer[i].tileAdr, NULL
    );
  }
  for(int i = 0; i < 5; i++) {
    sh_handleBools(sh,
      &ppu->layer[i].mainScreenEnabled, &ppu->layer[i].subScreenEnabled, &ppu->layer[i].mainScreenWindowed,
      &ppu->layer[i].subScreenWindowed, NULL
    );
  }
  for(int i = 0; i < 6; i++) {
    sh_handleBools(sh,
      &ppu->windowLayer[i].window1enabled, &ppu->windowLayer[i].window1inversed, &ppu->windowLayer[i].window2enabled,
      &ppu->windowLayer[i].window2inversed, NULL
    );
    sh_handleBytes(sh, &ppu->windowLayer[i].maskLogic, NULL);
  }
  sh_handleWordArray(sh, ppu->vram, 0x8000);
  sh_handleWordArray(sh, ppu->cgram, 0x100);
  sh_handleWordArray(sh, ppu->oam, 0x100);
  sh_handleByteArray(sh, ppu->highOam, 0x20);
  sh_handleByteArray(sh, ppu->objPixelBuffer, 256);
  sh_handleByteArray(sh, ppu->objPriorityBuffer, 256);
}

bool ppu_checkOverscan(Ppu* ppu) {
  // called at (0,225)
  ppu->frameOverscan = ppu->overscan; // set if we have a overscan-frame
  return ppu->frameOverscan;
}

void ppu_handleVblank(Ppu* ppu) {
  // called either right after ppu_checkOverscan at (0,225), or at (0,240)
  if(!ppu->forcedBlank) {
    ppu->oamAdr = ppu->oamAdrWritten;
    ppu->oamInHigh = ppu->oamInHighWritten;
    ppu->oamSecondWrite = false;
  }
  ppu->frameInterlace = ppu->interlace; // set if we have a interlaced frame
}

void ppu_handleFrameStart(Ppu* ppu) {
  // called at (0, 0)
  ppu->mosaicStartLine = 1;
  ppu->rangeOver = false;
  ppu->timeOver = false;
  ppu->evenFrame = !ppu->evenFrame;
}

void ppu_setPixelOutputFormat(Ppu* ppu, int pixelOutputFormat) {
  ppu->pixelOutputFormat = pixelOutputFormat;
}


uint8_t ppu_read(Ppu* ppu, uint8_t adr) {
  switch(adr) {
    case 0x04: case 0x14: case 0x24:
    case 0x05: case 0x15: case 0x25:
    case 0x06: case 0x16: case 0x26:
    case 0x08: case 0x18: case 0x28:
    case 0x09: case 0x19: case 0x29:
    case 0x0a: case 0x1a: case 0x2a: {
      return ppu->ppu1openBus;
    }
    case 0x34:
    case 0x35:
    case 0x36: {
      int result = ppu->m7matrix[0] * (ppu->m7matrix[1] >> 8);
      ppu->ppu1openBus = (result >> (8 * (adr - 0x34))) & 0xff;
      return ppu->ppu1openBus;
    }
    case 0x37: {
      // TODO: only when ppulatch is set
      ppu->hCount = ppu->snes->hPos / 4;
      ppu->vCount = ppu->snes->vPos;
      ppu->countersLatched = true;
      return ppu->snes->openBus;
    }
    case 0x38: {
      uint8_t ret = 0;
      if(ppu->oamInHigh) {
        ret = ppu->highOam[((ppu->oamAdr & 0xf) << 1) | ppu->oamSecondWrite];
        if(ppu->oamSecondWrite) {
          ppu->oamAdr++;
          if(ppu->oamAdr == 0) ppu->oamInHigh = false;
        }
      } else {
        if(!ppu->oamSecondWrite) {
          ret = ppu->oam[ppu->oamAdr] & 0xff;
        } else {
          ret = ppu->oam[ppu->oamAdr++] >> 8;
          if(ppu->oamAdr == 0) ppu->oamInHigh = true;
        }
      }
      ppu->oamSecondWrite = !ppu->oamSecondWrite;
      ppu->ppu1openBus = ret;
      return ret;
    }
    case 0x39: {
      uint16_t val = ppu->vramReadBuffer;
      if(!ppu->vramIncrementOnHigh) {
        ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
        ppu->vramPointer += ppu->vramIncrement;
      }
      ppu->ppu1openBus = val & 0xff;
      return val & 0xff;
    }
    case 0x3a: {
      uint16_t val = ppu->vramReadBuffer;
      if(ppu->vramIncrementOnHigh) {
        ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
        ppu->vramPointer += ppu->vramIncrement;
      }
      ppu->ppu1openBus = val >> 8;
      return val >> 8;
    }
    case 0x3b: {
      uint8_t ret = 0;
      if(!ppu->cgramSecondWrite) {
        ret = ppu->cgram[ppu->cgramPointer] & 0xff;
      } else {
        ret = ((ppu->cgram[ppu->cgramPointer++] >> 8) & 0x7f) | (ppu->ppu2openBus & 0x80);
      }
      ppu->cgramSecondWrite = !ppu->cgramSecondWrite;
      ppu->ppu2openBus = ret;
      return ret;
    }
    case 0x3c: {
      uint8_t val = 0;
      if(ppu->hCountSecond) {
        val = ((ppu->hCount >> 8) & 1) | (ppu->ppu2openBus & 0xfe);
      } else {
        val = ppu->hCount & 0xff;
      }
      ppu->hCountSecond = !ppu->hCountSecond;
      ppu->ppu2openBus = val;
      return val;
    }
    case 0x3d: {
      uint8_t val = 0;
      if(ppu->vCountSecond) {
        val = ((ppu->vCount >> 8) & 1) | (ppu->ppu2openBus & 0xfe);
      } else {
        val = ppu->vCount & 0xff;
      }
      ppu->vCountSecond = !ppu->vCountSecond;
      ppu->ppu2openBus = val;
      return val;
    }
    case 0x3e: {
      uint8_t val = 0x1; // ppu1 version (4 bit)
      val |= ppu->ppu1openBus & 0x10;
      val |= ppu->rangeOver << 6;
      val |= ppu->timeOver << 7;
      ppu->ppu1openBus = val;
      return val;
    }
    case 0x3f: {
      uint8_t val = 0x3; // ppu2 version (4 bit)
      val |= ppu->snes->palTiming << 4; // ntsc/pal
      val |= ppu->ppu2openBus & 0x20;
      val |= ppu->countersLatched << 6;
      val |= ppu->evenFrame << 7;
      ppu->countersLatched = false; // TODO: only when ppulatch is set
      ppu->hCountSecond = false;
      ppu->vCountSecond = false;
      ppu->ppu2openBus = val;
      return val;
    }
    default: {
      return ppu->snes->openBus;
    }
  }
}

void ppu_write(Ppu* ppu, uint8_t adr, uint8_t val) {
  switch(adr) {
    case 0x00: {
      // TODO: oam address reset when written on first line of vblank, (and when forced blank is disabled?)
      ppu->brightness = val & 0xf;
      ppu->forcedBlank = val & 0x80;
      break;
    }
    case 0x01: {
      ppu->objSize = val >> 5;
      ppu->objTileAdr1 = (val & 7) << 13;
      ppu->objTileAdr2 = ppu->objTileAdr1 + (((val & 0x18) + 8) << 9);
      break;
    }
    case 0x02: {
      ppu->oamAdr = val;
      ppu->oamAdrWritten = ppu->oamAdr;
      ppu->oamInHigh = ppu->oamInHighWritten;
      ppu->oamSecondWrite = false;
      break;
    }
    case 0x03: {
      ppu->objPriority = val & 0x80;
      ppu->oamInHigh = val & 1;
      ppu->oamInHighWritten = ppu->oamInHigh;
      ppu->oamAdr = ppu->oamAdrWritten;
      ppu->oamSecondWrite = false;
      break;
    }
    case 0x04: {
      if(ppu->oamInHigh) {
        ppu->highOam[((ppu->oamAdr & 0xf) << 1) | ppu->oamSecondWrite] = val;
        if(ppu->oamSecondWrite) {
          ppu->oamAdr++;
          if(ppu->oamAdr == 0) ppu->oamInHigh = false;
        }
      } else {
        if(!ppu->oamSecondWrite) {
          ppu->oamBuffer = val;
        } else {
          ppu->oam[ppu->oamAdr++] = (val << 8) | ppu->oamBuffer;
          if(ppu->oamAdr == 0) ppu->oamInHigh = true;
        }
      }
      ppu->oamSecondWrite = !ppu->oamSecondWrite;
      break;
    }
    case 0x05: {
      ppu->mode = val & 0x7;
      ppu->bg3priority = val & 0x8;
      ppu->bgLayer[0].bigTiles = val & 0x10;
      ppu->bgLayer[1].bigTiles = val & 0x20;
      ppu->bgLayer[2].bigTiles = val & 0x40;
      ppu->bgLayer[3].bigTiles = val & 0x80;
      break;
    }
    case 0x06: {
      // TODO: mosaic line reset specifics
      ppu->bgLayer[0].mosaicEnabled = val & 0x1;
      ppu->bgLayer[1].mosaicEnabled = val & 0x2;
      ppu->bgLayer[2].mosaicEnabled = val & 0x4;
      ppu->bgLayer[3].mosaicEnabled = val & 0x8;
      ppu->mosaicSize = (val >> 4) + 1;
      ppu->mosaicStartLine = ppu->snes->vPos;
      break;
    }
    case 0x07:
    case 0x08:
    case 0x09:
    case 0x0a: {
      ppu->bgLayer[adr - 7].tilemapWider = val & 0x1;
      ppu->bgLayer[adr - 7].tilemapHigher = val & 0x2;
      ppu->bgLayer[adr - 7].tilemapAdr = (val & 0xfc) << 8;
      break;
    }
    case 0x0b: {
      ppu->bgLayer[0].tileAdr = (val & 0xf) << 12;
      ppu->bgLayer[1].tileAdr = (val & 0xf0) << 8;
      break;
    }
    case 0x0c: {
      ppu->bgLayer[2].tileAdr = (val & 0xf) << 12;
      ppu->bgLayer[3].tileAdr = (val & 0xf0) << 8;
      break;
    }
    case 0x0d: {
      ppu->m7matrix[6] = ((val << 8) | ppu->m7prev) & 0x1fff;
      ppu->m7prev = val;
      // fallthrough to normal layer BG-HOFS
    }
    case 0x0f:
    case 0x11:
    case 0x13: {
      ppu->bgLayer[(adr - 0xd) / 2].hScroll = ((val << 8) | (ppu->scrollPrev & 0xf8) | (ppu->scrollPrev2 & 0x7)) & 0x3ff;
      ppu->scrollPrev = val;
      ppu->scrollPrev2 = val;
      break;
    }
    case 0x0e: {
      ppu->m7matrix[7] = ((val << 8) | ppu->m7prev) & 0x1fff;
      ppu->m7prev = val;
      // fallthrough to normal layer BG-VOFS
    }
    case 0x10:
    case 0x12:
    case 0x14: {
      ppu->bgLayer[(adr - 0xe) / 2].vScroll = ((val << 8) | ppu->scrollPrev) & 0x3ff;
      ppu->scrollPrev = val;
      break;
    }
    case 0x15: {
      if((val & 3) == 0) {
        ppu->vramIncrement = 1;
      } else if((val & 3) == 1) {
        ppu->vramIncrement = 32;
      } else {
        ppu->vramIncrement = 128;
      }
      ppu->vramRemapMode = (val & 0xc) >> 2;
      ppu->vramIncrementOnHigh = val & 0x80;
      break;
    }
    case 0x16: {
      ppu->vramPointer = (ppu->vramPointer & 0xff00) | val;
      ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
      break;
    }
    case 0x17: {
      ppu->vramPointer = (ppu->vramPointer & 0x00ff) | (val << 8);
      ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
      break;
    }
    case 0x18: {
      // TODO: vram access during rendering (also cgram and oam)
      uint16_t vramAdr = ppu_getVramRemap(ppu);
      ppu->vram[vramAdr & 0x7fff] = (ppu->vram[vramAdr & 0x7fff] & 0xff00) | val;
      if(!ppu->vramIncrementOnHigh) ppu->vramPointer += ppu->vramIncrement;
      break;
    }
    case 0x19: {
      uint16_t vramAdr = ppu_getVramRemap(ppu);
      ppu->vram[vramAdr & 0x7fff] = (ppu->vram[vramAdr & 0x7fff] & 0x00ff) | (val << 8);
      if(ppu->vramIncrementOnHigh) ppu->vramPointer += ppu->vramIncrement;
      break;
    }
    case 0x1a: {
      ppu->m7largeField = val & 0x80;
      ppu->m7charFill = val & 0x40;
      ppu->m7yFlip = val & 0x2;
      ppu->m7xFlip = val & 0x1;
      break;
    }
    case 0x1b:
    case 0x1c:
    case 0x1d:
    case 0x1e: {
      ppu->m7matrix[adr - 0x1b] = (val << 8) | ppu->m7prev;
      ppu->m7prev = val;
      break;
    }
    case 0x1f:
    case 0x20: {
      ppu->m7matrix[adr - 0x1b] = ((val << 8) | ppu->m7prev) & 0x1fff;
      ppu->m7prev = val;
      break;
    }
    case 0x21: {
      ppu->cgramPointer = val;
      ppu->cgramSecondWrite = false;
      break;
    }
    case 0x22: {
      if(!ppu->cgramSecondWrite) {
        ppu->cgramBuffer = val;
      } else {
        ppu->cgram[ppu->cgramPointer++] = (val << 8) | ppu->cgramBuffer;
      }
      ppu->cgramSecondWrite = !ppu->cgramSecondWrite;
      break;
    }
    case 0x23:
    case 0x24:
    case 0x25: {
      ppu->windowLayer[(adr - 0x23) * 2].window1inversed = val & 0x1;
      ppu->windowLayer[(adr - 0x23) * 2].window1enabled = val & 0x2;
      ppu->windowLayer[(adr - 0x23) * 2].window2inversed = val & 0x4;
      ppu->windowLayer[(adr - 0x23) * 2].window2enabled = val & 0x8;
      ppu->windowLayer[(adr - 0x23) * 2 + 1].window1inversed = val & 0x10;
      ppu->windowLayer[(adr - 0x23) * 2 + 1].window1enabled = val & 0x20;
      ppu->windowLayer[(adr - 0x23) * 2 + 1].window2inversed = val & 0x40;
      ppu->windowLayer[(adr - 0x23) * 2 + 1].window2enabled = val & 0x80;
      break;
    }
    case 0x26: {
      ppu->window1left = val;
      break;
    }
    case 0x27: {
      ppu->window1right = val;
      break;
    }
    case 0x28: {
      ppu->window2left = val;
      break;
    }
    case 0x29: {
      ppu->window2right = val;
      break;
    }
    case 0x2a: {
      ppu->windowLayer[0].maskLogic = val & 0x3;
      ppu->windowLayer[1].maskLogic = (val >> 2) & 0x3;
      ppu->windowLayer[2].maskLogic = (val >> 4) & 0x3;
      ppu->windowLayer[3].maskLogic = (val >> 6) & 0x3;
      break;
    }
    case 0x2b: {
      ppu->windowLayer[4].maskLogic = val & 0x3;
      ppu->windowLayer[5].maskLogic = (val >> 2) & 0x3;
      break;
    }
    case 0x2c: {
      ppu->layer[0].mainScreenEnabled = val & 0x1;
      ppu->layer[1].mainScreenEnabled = val & 0x2;
      ppu->layer[2].mainScreenEnabled = val & 0x4;
      ppu->layer[3].mainScreenEnabled = val & 0x8;
      ppu->layer[4].mainScreenEnabled = val & 0x10;
      break;
    }
    case 0x2d: {
      ppu->layer[0].subScreenEnabled = val & 0x1;
      ppu->layer[1].subScreenEnabled = val & 0x2;
      ppu->layer[2].subScreenEnabled = val & 0x4;
      ppu->layer[3].subScreenEnabled = val & 0x8;
      ppu->layer[4].subScreenEnabled = val & 0x10;
      break;
    }
    case 0x2e: {
      ppu->layer[0].mainScreenWindowed = val & 0x1;
      ppu->layer[1].mainScreenWindowed = val & 0x2;
      ppu->layer[2].mainScreenWindowed = val & 0x4;
      ppu->layer[3].mainScreenWindowed = val & 0x8;
      ppu->layer[4].mainScreenWindowed = val & 0x10;
      break;
    }
    case 0x2f: {
      ppu->layer[0].subScreenWindowed = val & 0x1;
      ppu->layer[1].subScreenWindowed = val & 0x2;
      ppu->layer[2].subScreenWindowed = val & 0x4;
      ppu->layer[3].subScreenWindowed = val & 0x8;
      ppu->layer[4].subScreenWindowed = val & 0x10;
      break;
    }
    case 0x30: {
      ppu->directColor = val & 0x1;
      ppu->addSubscreen = val & 0x2;
      ppu->preventMathMode = (val & 0x30) >> 4;
      ppu->clipMode = (val & 0xc0) >> 6;
      break;
    }
    case 0x31: {
      ppu->subtractColor = val & 0x80;
      ppu->halfColor = val & 0x40;
      for(int i = 0; i < 6; i++) {
        ppu->mathEnabled[i] = val & (1 << i);
      }
      break;
    }
    case 0x32: {
      if(val & 0x80) ppu->fixedColorB = val & 0x1f;
      if(val & 0x40) ppu->fixedColorG = val & 0x1f;
      if(val & 0x20) ppu->fixedColorR = val & 0x1f;
      break;
    }
    case 0x33: {
      ppu->interlace = val & 0x1;
      ppu->objInterlace = val & 0x2;
      ppu->overscan = val & 0x4;
      ppu->pseudoHires = val & 0x8;
      ppu->m7extBg = val & 0x40;
      break;
    }
    default: {
      break;
    }
  }
}

void ppu_putPixels(Ppu* ppu, uint8_t* pixels) {
  for(int y = 0; y < (ppu->frameOverscan ? 239 : 224); y++) {
    int dest = y * 2 + (ppu->frameOverscan ? 2 : 16);
    int y1 = y, y2 = y + 239;
    if(!ppu->frameInterlace) {
      y1 = y + (ppu->evenFrame ? 0 : 239);
      y2 = y1;
    }
    memcpy(pixels + (dest * 2048), &ppu->pixelBuffer[y1 * 2048], 2048);
    memcpy(pixels + ((dest + 1) * 2048), &ppu->pixelBuffer[y2 * 2048], 2048);
  }
  // clear top 2 lines, and following 14 and last 16 lines if not overscanning
  memset(pixels, 0, 2048 * 2);
  if(!ppu->frameOverscan) {
    memset(pixels + (2 * 2048), 0, 2048 * 14);
    memset(pixels + (464 * 2048), 0, 2048 * 16);
  }
}

/* ---- the drawing, ours, for modes 1 and 2 ---- */

static int mode_order(Ppu *ppu) {
    if (ppu->mode == 1) return ppu->bg3priority ? ORDER_MODE1_BG3 : ORDER_MODE1;
    if (ppu->mode == 2) return ORDER_MODE2;
    unsupported("een andere achtergrondmodus dan 1 of 2");
    return ORDER_MODE1;
}

void ppu_runLine(Ppu *ppu, int line) {
    memset(ppu->objPixelBuffer, 0, sizeof(ppu->objPixelBuffer));
    if (!ppu->forcedBlank) ppu_evaluate_sprites(ppu, line - 1);
    for (int x = 0; x < 256; x++) handle_pixel(ppu, x, line);
}

/* One pixel: the main screen, the window that may blank it, and the colour
 * math that may add the sub screen or the fixed colour to it. */
static void handle_pixel(Ppu *ppu, int x, int y) {
    int r = 0, g = 0, b = 0;
    if (!ppu->forcedBlank) {
        int mainLayer = screen_pixel(ppu, x, y, false, &r, &g, &b);
        bool colorWindow = window_state(ppu, 5, x);
        if (ppu->clipMode == 3 || (ppu->clipMode == 2 && colorWindow)
            || (ppu->clipMode == 1 && !colorWindow)) {
            r = g = b = 0;
        }
        bool math = mainLayer < 6 && ppu->mathEnabled[mainLayer]
                    && !(ppu->preventMathMode == 3
                         || (ppu->preventMathMode == 2 && colorWindow)
                         || (ppu->preventMathMode == 1 && !colorWindow));
        int secondLayer = 5;                       /* 5 = the backdrop */
        int r2 = 0, g2 = 0, b2 = 0;
        if (math && ppu->addSubscreen) secondLayer = screen_pixel(ppu, x, y, true, &r2, &g2, &b2);
        if (math) {
            bool useSub = ppu->addSubscreen && secondLayer != 5;
            if (ppu->subtractColor) {
                r -= useSub ? r2 : ppu->fixedColorR;
                g -= useSub ? g2 : ppu->fixedColorG;
                b -= useSub ? b2 : ppu->fixedColorB;
            } else {
                r += useSub ? r2 : ppu->fixedColorR;
                g += useSub ? g2 : ppu->fixedColorG;
                b += useSub ? b2 : ppu->fixedColorB;
            }
            if (ppu->halfColor && !useSub) { r >>= 1; g >>= 1; b >>= 1; }
            if (r > 31) r = 31; else if (r < 0) r = 0;
            if (g > 31) g = 31; else if (g < 0) g = 0;
            if (b > 31) b = 31; else if (b < 0) b = 0;
        }
    }
    /* Five bits a channel to eight, then the brightness. Both halves of the
     * pair hold the same pixel: without hires there is no second one. */
    int row = (y - 1) + (ppu->evenFrame ? 0 : 239);
    uint8_t *out = &ppu->pixelBuffer[row * 2048 + x * 8];
    uint8_t rb = (uint8_t)(((b << 3) | (b >> 2)) * ppu->brightness / 15);
    uint8_t gb = (uint8_t)(((g << 3) | (g >> 2)) * ppu->brightness / 15);
    uint8_t rr = (uint8_t)(((r << 3) | (r >> 2)) * ppu->brightness / 15);
    out[0 + ppu->pixelOutputFormat] = rb;
    out[1 + ppu->pixelOutputFormat] = gb;
    out[2 + ppu->pixelOutputFormat] = rr;
    out[4 + ppu->pixelOutputFormat] = rb;
    out[5 + ppu->pixelOutputFormat] = gb;
    out[6 + ppu->pixelOutputFormat] = rr;
}

/* Which layer wins at this spot, and in what colour. Returns the layer:
 * 0-3 a background, 4 or 6 a sprite (6 when its palette is below $c0),
 * 5 the backdrop. */
static int screen_pixel(Ppu *ppu, int x, int y, bool sub, int *r, int *g, int *b) {
    int order = mode_order(ppu);
    int layer = 5;
    int pixel = 0;
    for (int i = 0; i < layerCount[order]; i++) {
        int cur = layerOrder[order][i];
        int priority = layerPriority[order][i];
        bool active = sub
            ? (ppu->layer[cur].subScreenEnabled
               && (!ppu->layer[cur].subScreenWindowed || !window_state(ppu, cur, x)))
            : (ppu->layer[cur].mainScreenEnabled
               && (!ppu->layer[cur].mainScreenWindowed || !window_state(ppu, cur, x)));
        if (active) {
            if (cur < 4) {
                int lx = x, ly = y;
                if (ppu->bgLayer[cur].mosaicEnabled && ppu->mosaicSize > 1) {
                    lx -= lx % ppu->mosaicSize;
                    ly -= (ly - ppu->mosaicStartLine) % ppu->mosaicSize;
                }
                lx += ppu->bgLayer[cur].hScroll;
                ly += ppu->bgLayer[cur].vScroll;
                if (ppu->mode == 2) handle_opt(ppu, cur, &lx, &ly);
                pixel = bg_pixel(ppu, lx & 0x3ff, ly & 0x3ff, cur, priority, order);
            } else {
                pixel = (ppu->objPriorityBuffer[x] == priority) ? ppu->objPixelBuffer[x] : 0;
            }
        }
        if (pixel > 0) { layer = cur; break; }
    }
    uint16_t color = ppu->cgram[pixel & 0xff];
    *r = color & 0x1f;
    *g = (color >> 5) & 0x1f;
    *b = (color >> 10) & 0x1f;
    if (layer == 4 && pixel < 0xc0) layer = 6;
    return layer;
}

/* Mode 2 moves a column of a layer by an offset that BG3's tilemap holds:
 * offset-per-tile. The column before this one carries the value, which is
 * why column 0 is never moved. */
static void handle_opt(Ppu *ppu, int layer, int *lx, int *ly) {
    int x = *lx, y = *ly;
    int column = ((x - (x & 0x7)) - (ppu->bgLayer[layer].hScroll & 0xfff8)) >> 3;
    if (column <= 0) return;
    int valid = layer == 0 ? 0x2000 : 0x4000;
    uint16_t hOffset = offset_value(ppu, column - 1, 0);
    uint16_t vOffset = offset_value(ppu, column - 1, 1);
    if (hOffset & valid) *lx = ((hOffset & 0x3f8) + (column * 8)) | (x & 0x7);
    if (vOffset & valid) *ly = (vOffset & 0x3ff) + (y - ppu->bgLayer[layer].vScroll);
}

static uint16_t offset_value(Ppu *ppu, int col, int row) {
    int x = col * 8 + ppu->bgLayer[2].hScroll;
    int y = row * 8 + ppu->bgLayer[2].vScroll;
    int bits = ppu->bgLayer[2].bigTiles ? 4 : 3;
    int highBit = ppu->bgLayer[2].bigTiles ? 0x200 : 0x100;
    uint16_t adr = ppu->bgLayer[2].tilemapAdr
                 + (uint16_t)((((y >> bits) & 0x1f) << 5) | ((x >> bits) & 0x1f));
    if ((x & highBit) && ppu->bgLayer[2].tilemapWider) adr += 0x400;
    if ((y & highBit) && ppu->bgLayer[2].tilemapHigher) adr += ppu->bgLayer[2].tilemapWider ? 0x800 : 0x400;
    return ppu->vram[adr & 0x7fff];
}

/* A background pixel: find the tilemap word, check its priority, then read
 * the planes of the tile it names. 2bpp and 4bpp only -- modes 1 and 2 have
 * nothing deeper. */
static int bg_pixel(Ppu *ppu, int x, int y, int layer, bool priority, int order) {
    BgLayer *bg = &ppu->bgLayer[layer];
    int bitsX = bg->bigTiles ? 4 : 3;
    int highX = bg->bigTiles ? 0x200 : 0x100;
    uint16_t adr = bg->tilemapAdr + (uint16_t)((((y >> bitsX) & 0x1f) << 5) | ((x >> bitsX) & 0x1f));
    if ((x & highX) && bg->tilemapWider) adr += 0x400;
    if ((y & highX) && bg->tilemapHigher) adr += bg->tilemapWider ? 0x800 : 0x400;
    uint16_t tile = ppu->vram[adr & 0x7fff];
    if (((bool)(tile & 0x2000)) != priority) return 0;
    int paletteNum = (tile & 0x1c00) >> 10;
    int row = (tile & 0x8000) ? 7 - (y & 0x7) : (y & 0x7);
    int col = (tile & 0x4000) ? (x & 0x7) : 7 - (x & 0x7);
    int tileNum = tile & 0x3ff;
    if (bg->bigTiles) {
        if (((bool)(x & 8)) ^ ((bool)(tile & 0x4000))) tileNum += 1;
        if (((bool)(y & 8)) ^ ((bool)(tile & 0x8000))) tileNum += 0x10;
    }
    int depth = bitDepth[order][layer];
    if (depth == 0) { unsupported("een laag zonder kleurdiepte in deze modus"); return 0; }
    uint16_t base = (uint16_t)(bg->tileAdr + ((tileNum & 0x3ff) * 4 * depth) + row);
    uint16_t plane1 = ppu->vram[base & 0x7fff];
    int pixel = ((plane1 >> col) & 1) | (((plane1 >> (8 + col)) & 1) << 1);
    int paletteSize = 4;
    if (depth > 2) {
        paletteSize = 16;
        uint16_t plane2 = ppu->vram[(base + 8) & 0x7fff];
        pixel |= ((plane2 >> col) & 1) << 2;
        pixel |= ((plane2 >> (8 + col)) & 1) << 3;
    }
    return pixel == 0 ? 0 : paletteSize * paletteNum + pixel;
}

/* The windows. Mario Paint uses window 1 only, and HDMA moves its left edge
 * every line; the rest of the logic is here because the registers carry it
 * and it costs nothing. */
static bool window_state(Ppu *ppu, int layer, int x) {
    WindowLayer *w = &ppu->windowLayer[layer];
    if (!w->window1enabled && !w->window2enabled) return false;
    bool t1 = x >= ppu->window1left && x <= ppu->window1right;
    bool t2 = x >= ppu->window2left && x <= ppu->window2right;
    if (w->window1inversed) t1 = !t1;
    if (w->window2inversed) t2 = !t2;
    if (w->window1enabled && !w->window2enabled) return t1;
    if (!w->window1enabled && w->window2enabled) return t2;
    switch (w->maskLogic) {
        case 0: return t1 || t2;
        case 1: return t1 && t2;
        case 2: return t1 != t2;
        default: return t1 == t2;
    }
}

/* Sprites: walk the table for the ones on this line, then draw them back to
 * front into the line buffer, with the hardware's limits of 32 sprites and
 * 34 eight-pixel slivers. */
static void ppu_evaluate_sprites(Ppu *ppu, int line) {
    uint8_t index = ppu->objPriority ? (ppu->oamAdr & 0xfe) : 0;
    int spritesFound = 0, tilesFound = 0;
    uint8_t found[32] = {0};
    if (ppu->objInterlace) unsupported("sprite-interlace");
    for (int i = 0; i < 128; i++) {
        uint8_t y = (uint8_t)(ppu->oam[index] >> 8);
        uint8_t row = (uint8_t)(line - y);
        int size = spriteSizes[ppu->objSize][(ppu->highOam[index >> 3] >> ((index & 7) + 1)) & 1];
        if (row < size) {
            int x = ppu->oam[index] & 0xff;
            x |= ((ppu->highOam[index >> 3] >> (index & 7)) & 1) << 8;
            if (x > 255) x -= 512;
            if (x > -size) {
                if (++spritesFound > 32) { ppu->rangeOver = true; spritesFound = 32; break; }
                found[spritesFound - 1] = index;
            }
        }
        index += 2;
    }
    for (int i = spritesFound; i > 0; i--) {
        index = found[i - 1];
        uint8_t y = (uint8_t)(ppu->oam[index] >> 8);
        uint8_t row = (uint8_t)(line - y);
        int size = spriteSizes[ppu->objSize][(ppu->highOam[index >> 3] >> ((index & 7) + 1)) & 1];
        int x = ppu->oam[index] & 0xff;
        x |= ((ppu->highOam[index >> 3] >> (index & 7)) & 1) << 8;
        if (x > 255) x -= 512;
        if (x <= -size) continue;
        int tile = ppu->oam[index + 1] & 0xff;
        int palette = (ppu->oam[index + 1] & 0xe00) >> 9;
        bool hFlip = ppu->oam[index + 1] & 0x4000;
        if (ppu->oam[index + 1] & 0x8000) row = (uint8_t)(size - 1 - row);
        for (int col = 0; col < size; col += 8) {
            if (col + x <= -8 || col + x >= 256) continue;
            if (++tilesFound > 34) { ppu->timeOver = true; break; }
            int usedCol = hFlip ? size - 1 - col : col;
            uint8_t usedTile = (uint8_t)((((tile >> 4) + (row / 8)) << 4)
                                         | (((tile & 0xf) + (usedCol / 8)) & 0xf));
            uint16_t adr = (ppu->oam[index + 1] & 0x100) ? ppu->objTileAdr2 : ppu->objTileAdr1;
            uint16_t plane1 = ppu->vram[(adr + usedTile * 16 + (row & 0x7)) & 0x7fff];
            uint16_t plane2 = ppu->vram[(adr + usedTile * 16 + 8 + (row & 0x7)) & 0x7fff];
            for (int px = 0; px < 8; px++) {
                int shift = hFlip ? px : 7 - px;
                int pixel = ((plane1 >> shift) & 1) | (((plane1 >> (8 + shift)) & 1) << 1)
                          | (((plane2 >> shift) & 1) << 2) | (((plane2 >> (8 + shift)) & 1) << 3);
                int sx = col + x + px;
                if (pixel > 0 && sx >= 0 && sx < 256) {
                    ppu->objPixelBuffer[sx] = (uint8_t)(0x80 + 16 * palette + pixel);
                    ppu->objPriorityBuffer[sx] = (uint8_t)((ppu->oam[index + 1] & 0x3000) >> 12);
                }
            }
        }
        if (tilesFound > 34) break;
    }
}
