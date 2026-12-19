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

void spc_runOpcode(Spc *spc);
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

static void spc_func_register_always(uint16_t addr, spc_func_t func);

/* A routine that talks to the other processor is registered in pieces, one
 * per instruction boundary that has to stay a boundary (see spc_driver.c).
 * The pieces belong together, so SNESRECOMP_SPC_ONLY names only the
 * address the routine starts at and `group` carries it. */
void spc_func_register_part(uint16_t group, uint16_t addr, spc_func_t func) {
    if (!wanted(group)) return;
    spc_func_register_always(addr, func);
}

void spc_func_register(uint16_t addr, spc_func_t func) {
    if (!wanted(addr)) return;
    spc_func_register_always(addr, func);
}

static void spc_func_register_always(uint16_t addr, spc_func_t func) {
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
/* Time spent inside routines this one called. spc_finish() adds it to the
 * routine's own cost, because a caller cannot know beforehand how long the
 * callee takes. */
static unsigned long s_nested_ticks;

/* Call another routine of the driver and let the chip run it to the end.
 * The callee may be translated -- then the hook picks it up -- or not, and
 * then the chip's own interpreter runs it; either way it costs what it
 * costs and that time is charged to the caller. The return address is a
 * sentinel the driver never executes, so the RET at the end of the callee
 * lands on it and the loop stops. */
#define SPC_CALL_SENTINEL 0xFFEE

void spc_call(uint16_t addr) {
    Spc *spc = s_spc;
    uint8_t saved_sp = spc->sp;
    uint16_t saved_pc = spc->pc;
    /* The two pushes are the CALL's own work, not the callee's, so they are
     * counted before the clock starts on the callee -- otherwise the caller
     * is charged for them twice and every call runs two cycles long. */
    spc_push8((uint8_t)(SPC_CALL_SENTINEL >> 8));
    spc_push8((uint8_t)(SPC_CALL_SENTINEL & 0xff));
    unsigned long before = g_spc_tick_count;
    spc->pc = addr;
    unsigned long guard = 0;
    while (spc->pc != SPC_CALL_SENTINEL) {
        spc_runOpcode(spc);
        if (++guard > 2000000u) {
            fprintf(stderr, "spc_call: $%04X komt niet terug\n", addr);
            spc->sp = saved_sp;
            break;
        }
    }
    spc->pc = saved_pc;
    s_nested_ticks += g_spc_tick_count - before;
}

/* Leave the routine by jumping somewhere else in the driver instead of
 * returning: set where the chip carries on and let it do the rest. No RET,
 * so the return address stays on the stack for whoever eventually does
 * return. */
/* Hand the chip a CALL instead of running the callee nested.
 *
 * spc_call runs the callee to completion inside one instruction of the
 * chip, which is right for a callee that only touches memory. It is wrong
 * for one that waits on the other processor: the other processor gets its
 * turn only between instructions, so a wait inside spc_call waits forever.
 * $0E9F, the upload handshake, spins on $00F4 until $CC appears there, and
 * translating the CALL to it as a nested call hung the driver outright.
 *
 * This does what the CALL does and then stops: the two pushes, and the
 * callee's address handed back to the chip, which goes there as its next
 * instruction. `at` is the cycle the CALL starts on, and `ret` the address
 * the callee returns to -- which has to be a piece of its own, or left to
 * the chip. */
void spc_call_handover(unsigned at, uint16_t callee, uint16_t ret) {
    spc_at(at + 6);                        /* the CALL's first six cycles */
    spc_push8((uint8_t)(ret >> 8));
    spc_push8((uint8_t)(ret & 0xff));
    s_spc->pc = callee;
}

void spc_jump(uint16_t addr) {
    s_spc->pc = addr;
}

/* Hold the clock until `cycle` cycles of the routine have passed, so the
 * access that follows happens where the chip would have made it. It only
 * matters for the registers at $00F2/$00F3, which are the mixer: it reads
 * them on its own clock, so a write that lands a few cycles early can fall
 * on the other side of a sample. For plain RAM only the total counts. */
void spc_at(unsigned cycle) {
    unsigned long used = g_spc_tick_count - s_entry_ticks - s_nested_ticks;
    while (used++ < cycle) s_spc->idle(s_spc->mem, false);
}

void spc_finish(unsigned cycles) {
    spc_return();
    unsigned long used = g_spc_tick_count - s_entry_ticks - s_nested_ticks;
    while (used++ < cycles) s_spc->idle(s_spc->mem, false);
}

/* SNESRECOMP_SPC_SPEND=<file>: how many cycles each translated routine has
 * spent in all, beside how often it ran. Two runs that differ only in
 * which routines are registered should spend the same, and the one whose
 * total moved is the one that miscounted. */
static unsigned long *s_spend, *s_spend_n;
static const char *s_spendPath;

static void spend_report(void) {
    if (!s_spend || !s_spendPath) return;
    FILE *f = fopen(s_spendPath, "w");
    if (!f) return;
    for (int i = 0; i < 0x10000; i++)
        if (s_spend_n[i]) fprintf(f, "%04X %lu %lu\n", i, s_spend_n[i], s_spend[i]);
    fclose(f);
}

/* SNESRECOMP_SPC_LEFT: every address the chip still runs itself, and how
 * often. This sits in the hook rather than in spc.c because the hook is
 * where the miss happens -- it returns false and the chip interprets -- and
 * because a diagnostic in the vendored file does not survive the next
 * revert of it. It is how the count of what is left is kept honest: the
 * number of translated call targets says nothing, since the loop the driver
 * spends its life in is not called by anything. */
static unsigned long *s_left;
static const char *s_leftPath;

/* SNESRECOMP_SPC_SPAN: the smallest and largest number of cycles each
 * address has cost, counted rather than looked up. The hook is called for
 * every instruction the chip runs, whether or not anything is registered
 * there, so two consecutive calls bracket one instruction exactly. That
 * matters for a branch, which costs two cycles when it falls through and
 * four when it is taken: a measurement that keeps only the last figure
 * reports whichever path happened to run last, and a translated branch
 * built on that figure is wrong down one of its two ways. */
static unsigned short *s_span_lo, *s_span_hi;
static const char *s_spanPath;
static uint16_t s_span_prev;
static unsigned long s_span_tick;
static int s_span_have;

static void span_report(void) {
    if (!s_span_lo || !s_spanPath) return;
    FILE *f = fopen(s_spanPath, "w");
    if (!f) return;
    for (int i = 0; i < 0x10000; i++)
        if (s_span_hi[i]) fprintf(f, "%04X %u %u\n", i, s_span_lo[i], s_span_hi[i]);
    fclose(f);
}

static void left_report(void) {
    if (!s_left || !s_leftPath) return;
    FILE *f = fopen(s_leftPath, "w");
    if (!f) return;
    unsigned long total = 0;
    int n = 0;
    for (int i = 0; i < 0x10000; i++)
        if (s_left[i]) { fprintf(f, "%04X %lu\n", i, s_left[i]); total += s_left[i]; n++; }
    fprintf(f, "# %d adressen, %lu instructies door de chip zelf\n", n, total);
    fclose(f);
}

static bool hook(Spc *spc) {
    s_spc = spc;
    {   static int tried;
        if (!tried) {
            const char *p = getenv("SNESRECOMP_SPC_LEFT");
            tried = 1;
            if (p && *p) {
                s_left = calloc(0x10000, sizeof *s_left);
                if (s_left) { s_leftPath = p; atexit(left_report); }
            }
        }
    }
    {   static int tried;
        if (!tried) {
            const char *p = getenv("SNESRECOMP_SPC_SPAN");
            tried = 1;
            if (p && *p) {
                s_span_lo = calloc(0x10000, sizeof *s_span_lo);
                s_span_hi = calloc(0x10000, sizeof *s_span_hi);
                if (s_span_lo && s_span_hi) { s_spanPath = p; atexit(span_report); }
            }
        }
        if (s_span_lo && s_span_have) {
            unsigned long cost = g_spc_tick_count - s_span_tick;
            if (cost > 0 && cost < 0x10000) {
                if (!s_span_hi[s_span_prev] || cost < s_span_lo[s_span_prev])
                    s_span_lo[s_span_prev] = (unsigned short)cost;
                if (cost > s_span_hi[s_span_prev])
                    s_span_hi[s_span_prev] = (unsigned short)cost;
            }
        }
        if (s_span_lo) { s_span_prev = spc->pc; s_span_tick = g_spc_tick_count; s_span_have = 1; }
    }
    spc_func_t fn = lookup(spc->pc);
    if (!fn) {
        if (s_left) s_left[spc->pc]++;
        return false;
    }
    {
        static int tried;
        if (!tried) {
            const char *p = getenv("SNESRECOMP_SPC_SPEND");
            tried = 1;
            if (p && *p) {
                s_spend = calloc(0x10000, sizeof *s_spend);
                s_spend_n = calloc(0x10000, sizeof *s_spend_n);
                if (s_spend && s_spend_n) { s_spendPath = p; atexit(spend_report); }
            }
        }
    }
    uint16_t at = spc->pc;
    unsigned long before = g_spc_tick_count;
    /* A routine can call another one, so both of these have to come back
     * as they were: the inner routine moves the entry mark, and without
     * restoring it the outer routine thinks it started much later and
     * pays out the wrong number of cycles. */
    unsigned long outer_nested = s_nested_ticks;
    unsigned long outer_entry = s_entry_ticks;
    s_entry_ticks = g_spc_tick_count;
    s_nested_ticks = 0;
    fn();
    s_nested_ticks = outer_nested;
    s_entry_ticks = outer_entry;
    if (s_spend) { s_spend[at] += g_spc_tick_count - before; s_spend_n[at]++; }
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
    fprintf(f, "# %d vertaalde routines, %lu aanroepen, %lu chipcycli\n", n, total, g_spc_tick_count);
    fclose(f);
}
