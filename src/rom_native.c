/* Loading this cartridge, and the handful of calls that sit beside it.
 *
 * LakeSnes' snes_other.c reads the header at six possible places, scores
 * each on a dozen guesses and takes the best, because it does not know what
 * it is being handed. This program does: a LoROM cartridge with its header
 * at $7FC0, or the same dump with a 512-byte copier header in front of it.
 * So the header is read where it is and checked, and a rom that is not
 * that is refused with a reason instead of mapped on a hunch.
 *
 * Everything else here is the plumbing that came with it: the input
 * setters, the battery, and the two state calls, whose format has to stay
 * exactly as it was -- netplay hands a state to the other side, and the
 * harness that checks translated routines against the chip saves one
 * before every routine it tries.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "snes.h"
#include "cart.h"
#include "ppu.h"
#include "dsp.h"
#include "statehandler.h"

static const int stateVersion = 2;      /* 2: snes->cycles became 64 bits */

/* $FFD9 of the header. The machine runs at another pace in the regions
 * that had PAL television, and this cartridge is one of them. */
static bool region_is_pal(uint8_t region) {
    return (region >= 0x02 && region <= 0x0C) || region == 0x11;
}

bool snes_loadRom(Snes* snes, const uint8_t* data, int length) {
    /* A copier header is 512 bytes in front of the dump; the rom itself is
     * a whole number of 32 KiB banks, so a remainder of 512 gives it away. */
    if (length % 0x8000 == 0x200) {
        data += 0x200;
        length -= 0x200;
    }
    if (length < 0x8000) {
        printf("Rom niet geladen: te klein (%d bytes)\n", length);
        return false;
    }

    const uint8_t* h = data + 0x7FC0;
    uint8_t mapmode = h[0x15];
    uint8_t chips   = h[0x16] & 0x0F;
    uint8_t copro   = h[0x16] >> 4;
    uint16_t sum    = (uint16_t)(h[0x1E] | (h[0x1F] << 8));
    uint16_t comp   = (uint16_t)(h[0x1C] | (h[0x1D] << 8));
    uint16_t reset  = (uint16_t)(h[0x3C] | (h[0x3D] << 8));

    char name[22];
    for (int i = 0; i < 21; i++) {
        uint8_t ch = h[i];
        name[i] = (ch >= 0x20 && ch < 0x7F) ? (char)ch : '.';
    }
    name[21] = 0;

    /* What makes this the cartridge we map: LoROM at $7FC0, a checksum
     * that is its own complement, a reset vector in the upper half of a
     * bank, and no coprocessor. */
    if ((mapmode & 0x0F) != 0x00 || (mapmode >> 4) > 3) {
        printf("Rom niet geladen: kopbyte $7FD5 is $%02X, geen LoROM\n", mapmode);
        return false;
    }
    if ((uint16_t)(sum + comp) != 0xFFFF) {
        printf("Rom niet geladen: de controlesom op $7FDE klopt niet tegen zijn"
               " complement ($%04X tegen $%04X)\n", sum, comp);
        return false;
    }
    if (reset < 0x8000) {
        printf("Rom niet geladen: de startvector wijst naar $%04X, buiten het"
               " romgebied van een LoROM\n", reset);
        return false;
    }
    if (copro != 0 || chips > 2) {
        printf("Rom niet geladen: de kop vraagt om een hulpchip"
               " (coprocessor %u, chips %u), en die heeft deze build niet\n",
               copro, chips);
        return false;
    }

    /* LoROM masks its addresses, so the rom has to be a power of two. A
     * dump that is not gets its tail repeated, which is how the cartridge
     * itself answers for the addresses it has no chip behind. */
    int padded = 0x8000;
    while (padded < length) padded *= 2;
    uint8_t* whole = malloc(padded);
    memcpy(whole, data, length);
    for (int filled = length, piece = 1; filled != padded; piece *= 2) {
        if (filled & piece) {
            memcpy(whole + filled, whole + filled - piece, piece);
            filled += piece;
        }
    }

    int ramSize = chips > 0 ? (0x400 << h[0x18]) : 0;
    bool pal = region_is_pal(h[0x19]);
    printf("Geladen: \"%s\" (%s), LoROM, %d KiB rom", name, pal ? "PAL" : "NTSC", padded / 1024);
    if (ramSize > 0) printf(", %d KiB accugeheugen", ramSize / 1024);
    printf("\n");

    cart_load(snes->cart, 1, whole, padded, ramSize);
    snes_reset(snes, true);
    snes->palTiming = pal;
    free(whole);
    return true;
}

void snes_setButtonState(Snes* snes, int player, int button, bool pressed) {
    Input* input = (player == 1) ? snes->input1 : snes->input2;
    if (pressed) input->currentState |= 1 << button;
    else         input->currentState &= ~(1 << button);
}

void snes_setMouseState(Snes* snes, int player, int16_t dx, int16_t dy, bool left, bool right) {
    Input* input = (player == 1) ? snes->input1 : snes->input2;
    input_setMouse(input, dx, dy, (uint8_t)((left ? 1 : 0) | (right ? 2 : 0)));
}

void snes_setSuperScopeState(Snes* snes, uint16_t x, uint16_t y, uint8_t buttons) {
    input_setSuperScope(snes->input2, x, y, buttons);   /* always on port 2 */
}

void snes_setInputDevice(Snes* snes, int player, int type) {
    Input* input = (player == 1) ? snes->input1 : snes->input2;
    input->type = (uint8_t)type;
    input->mouseAccumX = 0;
    input->mouseAccumY = 0;
    input->mouseButtons = 0;
    input->mouseReadBit = 0;
}

void snes_setPixelFormat(Snes* snes, int pixelFormat) {
    ppu_setPixelOutputFormat(snes->ppu, pixelFormat ? ppu_pixelOutputFormatBGRX
                                                    : ppu_pixelOutputFormatXBGR);
}

void snes_setPixels(Snes* snes, uint8_t* pixelData) {
    ppu_putPixels(snes->ppu, pixelData);               /* 4 * 512 * 480 bytes */
}

void snes_setSamples(Snes* snes, int16_t* sampleData, int samplesPerFrame) {
    dsp_getSamples(snes->apu->dsp, sampleData, samplesPerFrame);
}

int snes_saveBattery(Snes* snes, uint8_t* data) {
    int size = 0;
    cart_handleBattery(snes->cart, true, data, &size);
    return size;
}

bool snes_loadBattery(Snes* snes, uint8_t* data, int size) {
    return cart_handleBattery(snes->cart, false, data, &size);
}

int snes_saveState(Snes* snes, uint8_t* data) {
    StateHandler* sh = sh_init(true, NULL, 0);
    uint32_t id = 0x4653534C;                          /* 'LSSF' */
    uint32_t version = stateVersion;
    sh_handleInts(sh, &id, &version, &version, NULL);  /* the second is the length */
    cart_handleTypeState(snes->cart, sh);
    snes_handleState(snes, sh);
    sh_placeInt(sh, 8, sh->offset);
    if (data != NULL) memcpy(data, sh->data, sh->offset);
    int size = sh->offset;
    sh_free(sh);
    return size;
}

bool snes_loadState(Snes* snes, uint8_t* data, int size) {
    StateHandler* sh = sh_init(false, data, size);
    uint32_t id = 0, version = 0, length = 0;
    sh_handleInts(sh, &id, &version, &length, NULL);
    bool cartMatch = cart_handleTypeState(snes->cart, sh);
    if (id != 0x4653534C || version != stateVersion || length != (uint32_t)size || !cartMatch) {
        sh_free(sh);
        return false;
    }
    snes_handleState(snes, sh);
    sh_free(sh);
    return true;
}
