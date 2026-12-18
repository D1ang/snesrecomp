/* The sound driver, translated routine by routine.
 *
 * The driver the game uploads into the sound chip is the second program in
 * this project to come across into C. A routine moves over by being
 * written here and registered at the bottom; the chip then hands it its
 * address and runs this instead. Whether a routine was done right is not a
 * matter of listening: run the same scenario with SNESRECOMP_AUDIO_DUMP
 * before and after and compare the samples.
 *
 * The chip's direct page is page 0 or page 1 depending on the P flag, so
 * `MOV $50,A` is not simply a write to $0050. dp() carries that.
 */
#include "spc.h"
#include "snesrecomp/spc_funcs.h"

static uint16_t dp(uint8_t offset) {
    return (uint16_t)((spc_cpu()->p ? 0x0100 : 0x0000) | offset);
}

/* ---- $13EE: keep A as the current value of $50.
 *      MOV $50,A (4 cycles) + RET (5) = 9. ---- */
static void spc_13EE(void) {
    spc_write8(dp(0x50), spc_cpu()->a);
    spc_finish(9);
}

/* ---- $13F1: write A into the table at $02F0, indexed by X.
 *      MOV $02F0+X,A (6 cycles) + RET (5) = 11. ---- */
static void spc_13F1(void) {
    spc_write8((uint16_t)(0x02F0 + spc_cpu()->x), spc_cpu()->a);
    spc_finish(11);
}

/* The flags the chip sets on a result. Only N and Z here; the routines
 * below that touch C, V or H say so where they do it. */
static void set_nz(uint8_t value) {
    spc_cpu()->n = (value & 0x80) != 0;
    spc_cpu()->z = value == 0;
}

/* ---- $141D: clear the entry for X in the table at $0280.
 *      MOV A,#$00 (2) + MOV $0280+X,A (6) + RET (5) = 13. ---- */
static void spc_141D(void) {
    spc_cpu()->a = 0x00;
    set_nz(0x00);
    spc_write8((uint16_t)(0x0280 + spc_cpu()->x), 0x00);
    spc_finish(13);
}

/* ---- $074F: hand the mixer a register write -- Y picks the register at
 *      $00F2, A is the value at $00F3. Both writes are placed on the cycle
 *      the chip makes them, because the mixer runs on this same clock.
 *      MOV $00F2,Y (5) + MOV $00F3,A (5) + RET (5) = 15. ---- */
static void spc_074F(void) {
    /* The chip spends cycles 1-3 fetching the instruction, reads the
     * destination on cycle 4 and writes it on cycle 5; the second store
     * does the same on 9 and 10. spc_at(n) waits until n cycles have
     * passed, so the access that follows it is cycle n+1. */
    spc_at(3);  spc_read8(0x00F2);                  /* a store reads first */
    spc_write8(0x00F2, spc_cpu()->y);
    spc_at(8);  spc_read8(0x00F3);
    spc_write8(0x00F3, spc_cpu()->a);
    spc_finish(15);
}

/* ---- $0CAE: add the byte at [$16]+Y to the one at [$14]+Y, in place.
 *      MOV A,[$14]+Y (6) + ADC A,[$16]+Y (6) + MOV [$14]+Y,A (7)
 *      + RET (5) = 24. Carry, overflow and half-carry come out of the
 *      addition, as the chip's ADC leaves them. ---- */
static void spc_0CAE(void) {
    Spc *spc = spc_cpu();
    uint16_t src = (uint16_t)(spc_read16(dp(0x14)) + spc->y);
    uint16_t add = (uint16_t)(spc_read16(dp(0x16)) + spc->y);
    uint8_t a = spc_read8(src);
    uint8_t v = spc_read8(add);
    int result = a + v + (spc->c ? 1 : 0);
    spc->v = (a & 0x80) == (v & 0x80) && (v & 0x80) != (result & 0x80);
    spc->h = ((a & 0xf) + (v & 0xf) + (spc->c ? 1 : 0)) > 0xf;
    spc->c = result > 0xff;
    spc->a = (uint8_t)result;
    set_nz(spc->a);
    spc_write8(src, spc->a);
    spc_finish(24);
}

/* ---- $0933: step the 16-bit counter at $30+X by one, then keep it in Y.
 *      INC $30+X (5) + BNE (4 taken, 2 not) + INC $31+X (5)
 *      + MOV Y,A (2) + RET (5). The second INC only happens when the low
 *      byte wrapped, and the branch costs less when it is not taken, so
 *      the two paths are 16 and 19 cycles. ---- */
static void spc_0933(void) {
    Spc *spc = spc_cpu();
    uint16_t lo = dp((uint8_t)(0x30 + spc->x));
    uint8_t v = (uint8_t)(spc_read8(lo) + 1);
    spc_write8(lo, v);
    set_nz(v);
    unsigned cycles = 16;
    if (v == 0) {                       /* the low byte wrapped */
        uint16_t hi = dp((uint8_t)(0x31 + spc->x));
        uint8_t h = (uint8_t)(spc_read8(hi) + 1);
        spc_write8(hi, h);
        set_nz(h);
        cycles = 19;
    }
    spc->y = spc->a;
    set_nz(spc->y);
    spc_finish(cycles);
}

/* ---- $0A44: put A in the table at $0301 and clear the one at $0300.
 *      MOV $0301+X,A (6) + MOV A,#$00 (2) + MOV $0300+X,A (6)
 *      + RET (5) = 19. ---- */
static void spc_0A44(void) {
    Spc *spc = spc_cpu();
    spc_write8((uint16_t)(0x0301 + spc->x), spc->a);
    spc->a = 0x00;
    set_nz(0x00);
    spc_write8((uint16_t)(0x0300 + spc->x), 0x00);
    spc_finish(19);
}

/* ---- $13F5: nothing but a call to $0A44 and a return. The chip spends
 *      cycles 1-8 on the CALL itself, so the callee starts on cycle 9;
 *      CALL (8) + RET (5) = 13 of its own, plus whatever $0A44 takes. ---- */
static void spc_13F5(void) {
    /* The CALL costs 8: three fetches, then the two pushes of the return
     * address, then idles. spc_call() makes those two pushes itself, so it
     * starts at cycle 7 and the callee begins on cycle 9, where the chip
     * begins it. */
    spc_at(6);
    spc_call(0x0A44);
    spc_finish(13);
}

void spc_funcs_register_all(void) {
    spc_func_register(0x13EE, spc_13EE);
    spc_func_register(0x13F1, spc_13F1);
    spc_func_register(0x141D, spc_141D);
    spc_func_register(0x074F, spc_074F);
    spc_func_register(0x0CAE, spc_0CAE);
    spc_func_register(0x0933, spc_0933);
    spc_func_register(0x0A44, spc_0A44);
    spc_func_register(0x13F5, spc_13F5);
}
