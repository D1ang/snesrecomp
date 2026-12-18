/* The cartridge this game is in, and no other.
 *
 * LakeSnes' cart.c maps every cartridge type there is, and two of those
 * branches reach for a SuperFX and a DSP-1. Neither is in this cartridge,
 * but mentioning them is enough: all 141 functions of gsu.c and dsp1.c,
 * 2904 lines of coprocessor, were linked into the program and never run.
 *
 * Mario Paint is a plain LoROM cartridge -- map mode $20 -- of 1 MiB with
 * 32 KiB of battery-backed RAM, and that is what this file maps:
 *
 *   ROM   $8000-$FFFF of every bank, and every address of banks
 *         $40-$7D and $C0-$FF, in 32 KiB pieces
 *   RAM   $0000-$7FFF of banks $70-$7D and $F0-$FF
 *
 * Everything else reads as open bus, which is what the chip leaves on the
 * wires when nothing answers. A cartridge of another type is reported
 * rather than guessed at.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "cart.h"
#include "snes.h"
#include "statehandler.h"

/* Said once, if a rom ever turns up that this file does not map. */
static void unsupported(uint8_t type) {
    static uint8_t said;
    if (said == type) return;
    said = type;
    fprintf(stderr,
            "cart: dit is cartridgetype %u, en deze build kent alleen LoROM.\n"
            "      Alles leest als open bus; het spel zal niet starten.\n", type);
}

Cart* cart_init(Snes* snes) {
    Cart* cart = calloc(1, sizeof(Cart));
    cart->snes = snes;
    return cart;
}

void cart_free(Cart* cart) {
    free(cart->rom);
    free(cart->ram);
    free(cart);
}

void cart_reset(Cart* cart) {
    (void)cart;           /* the RAM has a battery behind it: it survives */
}

bool cart_handleTypeState(Cart* cart, StateHandler* sh) {
    if (sh->saving) {
        sh_handleBytes(sh, &cart->type, NULL);
        sh_handleInts(sh, &cart->romSize, &cart->ramSize, NULL);
        return true;
    }
    uint8_t type = 0;
    uint32_t romSize = 0, ramSize = 0;
    sh_handleBytes(sh, &type, NULL);
    sh_handleInts(sh, &romSize, &ramSize, NULL);
    return type == cart->type && romSize == cart->romSize && ramSize == cart->ramSize;
}

void cart_handleState(Cart* cart, StateHandler* sh) {
    if (cart->ram != NULL) sh_handleByteArray(sh, cart->ram, cart->ramSize);
}

void cart_load(Cart* cart, int type, uint8_t* rom, int romSize, int ramSize) {
    free(cart->rom);
    free(cart->ram);
    cart->type = (uint8_t)type;
    cart->rom = malloc(romSize);
    memcpy(cart->rom, rom, romSize);
    cart->romSize = romSize;
    cart->ram = ramSize > 0 ? calloc(1, ramSize) : NULL;
    cart->ramSize = ramSize;
    if (type != 0 && type != 1) unsupported((uint8_t)type);
}

bool cart_handleBattery(Cart* cart, bool save, uint8_t* data, int* size) {
    if (save) {
        *size = cart->ramSize;
        if (data == NULL) return true;
        if (cart->ram != NULL) memcpy(data, cart->ram, cart->ramSize);
        return true;
    }
    if (*size != (int)cart->ramSize) return false;
    if (cart->ram != NULL) memcpy(cart->ram, data, cart->ramSize);
    return true;
}

/* Banks $70-$7D and $F0-$FF hold the battery-backed RAM below $8000. Bank
 * $7E and $7F are the machine's own memory and never reach the cartridge. */
static bool is_ram(const Cart* cart, uint8_t bank, uint16_t adr) {
    return cart->ramSize > 0 && adr < 0x8000
           && ((bank >= 0x70 && bank < 0x7E) || bank >= 0xF0);
}

uint8_t cart_read(Cart* cart, uint8_t bank, uint16_t adr) {
    if (cart->type != 1) return cart->snes->openBus;
    if (is_ram(cart, bank, adr))
        return cart->ram[(((bank & 0x0F) << 15) | adr) & (cart->ramSize - 1)];
    bank &= 0x7F;
    if (adr >= 0x8000 || bank >= 0x40)
        return cart->rom[((bank << 15) | (adr & 0x7FFF)) & (cart->romSize - 1)];
    return cart->snes->openBus;
}

/* snes.c resets a DSP-1 for cartridge types 4 and 5, which this file never
 * hands it, so the call cannot happen -- but the linker wants the name. It
 * gets one that says what went wrong, rather than a quiet empty function. */
void dsp1_reset(void);
void dsp1_reset(void) {
    fprintf(stderr, "cart: er is om een DSP-1 gevraagd, en die zit niet in"
                    " deze cartridge\n");
}

void cart_write(Cart* cart, uint8_t bank, uint16_t adr, uint8_t val) {
    if (cart->type != 1) return;
    if (is_ram(cart, bank, adr))
        cart->ram[(((bank & 0x0F) << 15) | adr) & (cart->ramSize - 1)] = val;
    /* The ROM itself is read-only; a write to it goes nowhere, as it does
     * on the real thing. */
}
