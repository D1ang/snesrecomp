/* Translated routines of the sound driver.
 *
 * The driver the game uploads into the sound chip is the second program in
 * this project that has to come across into C -- the first was the 65816
 * in the cartridge. The chip calls these routines; this table lets a
 * translated one take over at its address, exactly as func_table.c does
 * for the main processor, so the two can be swapped one routine at a time
 * with the sample stream as the judge (SNESRECOMP_AUDIO_DUMP).
 *
 * A routine is entered as the chip entered it: the return address is on
 * the sound chip's stack. spc_return() pops it, which is what the RET at
 * the end of the routine would have done.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "spc.h"
#include "snesrecomp/spc_funcs.h"

#define SPC_TABLE_BITS 10
#define SPC_TABLE_SIZE (1u << SPC_TABLE_BITS)

typedef struct {
    uint16_t addr;
    spc_func_t func;
    bool occupied;
} SpcSlot;

static SpcSlot s_table[SPC_TABLE_SIZE];
static unsigned long s_calls[SPC_TABLE_SIZE];
static Spc *s_spc;

extern bool (*g_spcRecompHook)(Spc *spc);

static unsigned slot_of(uint16_t addr) {
    return (unsigned)(addr * 2654435761u) >> (32 - SPC_TABLE_BITS);
}

/* SNESRECOMP_SPC_ONLY=13EE,141D,... registers just those routines. A
 * translation that breaks the sound is found by halving this list, which
 * beats rebuilding for every guess. */
static bool wanted(uint16_t addr) {
    const char *only = getenv("SNESRECOMP_SPC_ONLY");
    if (!only || !*only) return true;
    char want[8];
    snprintf(want, sizeof want, "%04X", addr);
    return strstr(only, want) != NULL;
}

void spc_func_register(uint16_t addr, spc_func_t func) {
    if (!wanted(addr)) return;
    unsigned idx = slot_of(addr);
    for (unsigned i = 0; i < SPC_TABLE_SIZE; i++) {
        unsigned slot = (idx + i) & (SPC_TABLE_SIZE - 1);
        if (!s_table[slot].occupied || s_table[slot].addr == addr) {
            if (s_table[slot].occupied && s_table[slot].func != func)
                fprintf(stderr, "spc_func: $%04X staat er al in met een andere functie\n", addr);
            s_table[slot].addr = addr;
            s_table[slot].func = func;
            s_table[slot].occupied = true;
            return;
        }
    }
    fprintf(stderr, "spc_func: tabel vol, $%04X past er niet meer bij\n", addr);
}

static spc_func_t lookup(uint16_t addr) {
    unsigned idx = slot_of(addr);
    for (unsigned i = 0; i < SPC_TABLE_SIZE; i++) {
        unsigned slot = (idx + i) & (SPC_TABLE_SIZE - 1);
        if (!s_table[slot].occupied) return NULL;
        if (s_table[slot].addr == addr) {
            s_calls[slot]++;
            return s_table[slot].func;
        }
    }
    return NULL;
}

/* ---- what a translated routine works with ---- */

Spc *spc_cpu(void) { return s_spc; }

uint8_t spc_read8(uint16_t addr) { return s_spc->read(s_spc->mem, addr); }
void spc_write8(uint16_t addr, uint8_t val) { s_spc->write(s_spc->mem, addr, val); }

uint16_t spc_read16(uint16_t addr) {
    return (uint16_t)(spc_read8(addr) | (spc_read8((uint16_t)(addr + 1)) << 8));
}

void spc_push8(uint8_t val) {
    spc_write8((uint16_t)(0x0100 | s_spc->sp), val);
    s_spc->sp--;
}

uint8_t spc_pop8(void) {
    s_spc->sp++;
    return spc_read8((uint16_t)(0x0100 | s_spc->sp));
}

/* How much of the chip's time the routine has used so far. Every read,
 * write and idle of the chip is one cycle, so a translated routine that
 * does less work than the instructions it replaces leaves the chip early
 * -- and the mixer, which runs off that same clock, then makes its samples
 * at other moments. The first routine translated here drifted exactly that
 * way. spc_finish() charges the difference. */
extern unsigned long g_spc_tick_count;
static unsigned long s_entry_ticks;

/* The RET at the end of the routine: take the return address off the sound
 * chip's stack and carry on there. */
void spc_return(void) {
    uint8_t lo = spc_pop8();
    uint8_t hi = spc_pop8();
    s_spc->pc = (uint16_t)(lo | (hi << 8));
}

/* End of a routine: do its RET and then pad the chip's clock out to the
 * cycles the original instructions cost. SNESRECOMP_SPC_CYCLES measures
 * those per instruction, so the number in a routine is counted, not
 * guessed. */
/* Hold the clock until `cycle` cycles of the routine have passed, so the
 * access that follows happens where the chip would have made it. It only
 * matters for the registers at $00F2/$00F3, which are the mixer: it reads
 * them on its own clock, so a write that lands a few cycles early can fall
 * on the other side of a sample. For plain RAM only the total counts. */
void spc_at(unsigned cycle) {
    unsigned long used = g_spc_tick_count - s_entry_ticks;
    while (used++ < cycle) s_spc->idle(s_spc->mem, false);
}

void spc_finish(unsigned cycles) {
    spc_return();
    unsigned long used = g_spc_tick_count - s_entry_ticks;
    while (used++ < cycles) s_spc->idle(s_spc->mem, false);
}

static bool hook(Spc *spc) {
    s_spc = spc;
    spc_func_t fn = lookup(spc->pc);
    if (!fn) return false;
    s_entry_ticks = g_spc_tick_count;
    fn();
    return true;
}

void spc_funcs_install(Spc *spc) {
    s_spc = spc;
    g_spcRecompHook = hook;
    atexit(spc_funcs_report);
    spc_funcs_register_all();
}

void spc_funcs_report(void) {
    const char *path = getenv("SNESRECOMP_SPC_FUNCS");
    if (!path || !*path) return;
    FILE *f = fopen(path, "w");
    if (!f) return;
    unsigned long total = 0;
    int n = 0;
    for (unsigned i = 0; i < SPC_TABLE_SIZE; i++) {
        if (!s_table[i].occupied) continue;
        fprintf(f, "%04X %lu\n", s_table[i].addr, s_calls[i]);
        total += s_calls[i];
        n++;
    }
    fprintf(f, "# %d vertaalde routines, %lu aanroepen\n", n, total);
    fclose(f);
}
