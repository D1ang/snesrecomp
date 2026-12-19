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

/* The chip reads a direct-page word inside the page: the high byte of a
 * pointer at $FF is at $00, not at $0100. Only reachable with a large
 * index, which this driver does not use, but the chip is the standard. */
static uint16_t read_dp16(uint8_t offset) {
    return (uint16_t)(spc_read8(dp(offset))
                      | (spc_read8(dp((uint8_t)(offset + 1))) << 8));
}

/* MUL: Y * A, the product in YA, and the flags come off the high byte. */
static void mul_ya(void) {
    Spc *spc = spc_cpu();
    uint16_t result = (uint16_t)(spc->a * spc->y);
    spc->a = (uint8_t)result;
    spc->y = (uint8_t)(result >> 8);
    set_nz(spc->y);
}

/* CMP leaves A alone and sets only carry, N and Z. The chip does it by
 * adding the complement, which is why carry comes out the way it does. */
static uint8_t cmp_a(uint8_t value) {
    Spc *spc = spc_cpu();
    int result = spc->a + (uint8_t)(value ^ 0xff) + 1;
    spc->c = result > 0xff;
    set_nz((uint8_t)result);
    return (uint8_t)result;
}

/* SBC: subtract with borrow, with the carry, overflow and half-carry the
 * chip leaves behind. It too works by adding the complement. */
static void sbc_a(uint8_t value) {
    Spc *spc = spc_cpu();
    uint8_t v = (uint8_t)(value ^ 0xff);
    int result = spc->a + v + (spc->c ? 1 : 0);
    spc->v = (spc->a & 0x80) == (v & 0x80) && (v & 0x80) != (result & 0x80);
    spc->h = ((spc->a & 0xf) + (v & 0xf) + (spc->c ? 1 : 0)) > 0xf;
    spc->c = result > 0xff;
    spc->a = (uint8_t)result;
    set_nz(spc->a);
}

/* ADC, likewise. */
static void adc_a(uint8_t value) {
    Spc *spc = spc_cpu();
    int result = spc->a + value + (spc->c ? 1 : 0);
    spc->v = (spc->a & 0x80) == (value & 0x80) && (value & 0x80) != (result & 0x80);
    spc->h = ((spc->a & 0xf) + (value & 0xf) + (spc->c ? 1 : 0)) > 0xf;
    spc->c = result > 0xff;
    spc->a = (uint8_t)result;
    set_nz(spc->a);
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
    uint16_t src = (uint16_t)(read_dp16(0x14) + spc->y);
    uint16_t add = (uint16_t)(read_dp16(0x16) + spc->y);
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

/* ---- $13EA: clear A and carry on at $13DF. The BEQ is always taken --
 *      A was just made zero -- so this is a jump, not a branch.
 *      MOV A,#$00 (2) + BEQ taken (4) = 6, and the chip goes on from
 *      $13DF itself. ---- */
static void spc_13EA(void) {
    spc_cpu()->a = 0x00;
    set_nz(0x00);
    spc_at(6);
    spc_jump(0x13DF);
}

/* ---- $0931: read the byte at [$30+X], then step that pointer on.
 *      MOV A,[$30+X] (6) and from there it is $0933, which is translated
 *      above: 16 cycles when the low byte does not wrap, 19 when it does.
 *      ---- */
static void spc_0931(void) {
    Spc *spc = spc_cpu();
    uint16_t at = read_dp16((uint8_t)(0x30 + spc->x));
    spc->a = spc_read8(at);
    set_nz(spc->a);
    uint16_t lo = dp((uint8_t)(0x30 + spc->x));
    uint8_t v = (uint8_t)(spc_read8(lo) + 1);
    spc_write8(lo, v);
    set_nz(v);
    unsigned cycles = 6 + 16;
    if (v == 0) {
        uint16_t hi = dp((uint8_t)(0x31 + spc->x));
        uint8_t h = (uint8_t)(spc_read8(hi) + 1);
        spc_write8(hi, h);
        set_nz(h);
        cycles = 6 + 19;
    }
    spc->y = spc->a;
    set_nz(spc->y);
    spc_finish(cycles);
}

/* ---- $122C: three calls in a row, then return.
 *      CALL (8) x3 + RET (5) = 29 of its own, plus what the three take.
 *      Each call starts two cycles after the one before it ends, which is
 *      where spc_call puts the return address. ---- */
static void spc_122C(void) {
    spc_at(6);   spc_call(0x1236);
    spc_at(14);  spc_call(0x1244);
    spc_at(22);  spc_call(0x1252);
    spc_finish(29);
}

/* ---- $0B97: when bit 7 of $12 is set, put YA in $14 and then leave
 *      YA - $14 behind in YA. With the bit clear the routine is only the
 *      branch and the RET.
 *      BBC (7, or 5 when it falls through) + MOVW $14,YA (5)
 *      + MOVW YA,$0E (5) + SUBW $14 (5) + RET (5). ---- */
static void spc_0B97(void) {
    Spc *spc = spc_cpu();
    bool bit7 = (spc_read8(dp(0x12)) & 0x80) != 0;
    if (!bit7) {
        spc_finish(7 + 5);                      /* branch taken, straight to the RET */
        return;
    }
    uint16_t ya = (uint16_t)(spc->a | (spc->y << 8));
    spc_write8(dp(0x14), (uint8_t)ya);          /* MOVW $14,YA */
    spc_write8(dp(0x15), (uint8_t)(ya >> 8));
    ya = read_dp16(0x0E);                  /* MOVW YA,$0E */
    spc->a = (uint8_t)ya;
    spc->y = (uint8_t)(ya >> 8);
    spc->z = ya == 0;
    spc->n = (ya & 0x8000) != 0;
    uint16_t value = (uint16_t)(read_dp16(0x14) ^ 0xffff);   /* SUBW $14 */
    int result = ya + value + 1;
    spc->v = (ya & 0x8000) == (value & 0x8000) && (value & 0x8000) != (result & 0x8000);
    spc->h = ((ya & 0xfff) + (value & 0xfff) + 1) > 0xfff;
    spc->c = result > 0xffff;
    spc->z = (result & 0xffff) == 0;
    spc->n = (result & 0x8000) != 0;
    spc->a = (uint8_t)result;
    spc->y = (uint8_t)(result >> 8);
    spc_finish(5 + 5 + 5 + 5 + 5);
}

/* The chip's 16-bit increment of a direct-page word, flags and all: it
 * writes the low byte back before reading the high one. */
static void incw(uint8_t offset) {
    Spc *spc = spc_cpu();
    uint16_t lo = dp(offset), hi = dp((uint8_t)(offset + 1));
    uint16_t value = (uint16_t)(spc_read8(lo) + 1);
    spc_write8(lo, (uint8_t)value);
    value = (uint16_t)(value + (spc_read8(hi) << 8));
    spc_write8(hi, (uint8_t)(value >> 8));
    spc->z = value == 0;
    spc->n = (value & 0x8000) != 0;
}

/* ---- $0DFF: call $0B97, add the word at $10 to YA and put it back.
 *      CALL (8) + ADDW $10 (5) + MOVW $10,YA (5) + RET (5) = 23 of its
 *      own. ---- */
static void spc_0DFF(void) {
    Spc *spc = spc_cpu();
    spc_at(6);
    spc_call(0x0B97);
    uint16_t ya = (uint16_t)(spc->a | (spc->y << 8));
    uint16_t value = read_dp16(0x10);
    int result = ya + value;
    spc->v = (ya & 0x8000) == (value & 0x8000) && (value & 0x8000) != (result & 0x8000);
    spc->h = ((ya & 0xfff) + (value & 0xfff)) > 0xfff;
    spc->c = result > 0xffff;
    spc->z = (result & 0xffff) == 0;
    spc->n = (result & 0x8000) != 0;
    spc->a = (uint8_t)result;
    spc->y = (uint8_t)(result >> 8);
    spc_write8(dp(0x10), spc->a);                 /* MOVW $10,YA sets no flags */
    spc_write8(dp(0x11), spc->y);
    spc_finish(23);
}

/* ---- $0A82: copy the word at $0240+X into $30+X.
 *      Four moves of 5 cycles and a RET of 5 = 25. ---- */
static void spc_0A82(void) {
    Spc *spc = spc_cpu();
    spc->a = spc_read8((uint16_t)(0x0240 + spc->x));
    set_nz(spc->a);
    spc_write8(dp((uint8_t)(0x30 + spc->x)), spc->a);
    spc->a = spc_read8((uint16_t)(0x0241 + spc->x));
    set_nz(spc->a);
    spc_write8(dp((uint8_t)(0x31 + spc->x)), spc->a);
    spc_finish(25);
}

/* ---- $0B7A: copy the word at $0360+X into $10, high byte first.
 *      5 + 4 + 5 + 4 + 5 = 23. ---- */
static void spc_0B7A(void) {
    Spc *spc = spc_cpu();
    spc->a = spc_read8((uint16_t)(0x0361 + spc->x));
    set_nz(spc->a);
    spc_write8(dp(0x11), spc->a);
    spc->a = spc_read8((uint16_t)(0x0360 + spc->x));
    set_nz(spc->a);
    spc_write8(dp(0x10), spc->a);
    spc_finish(23);
}

/* ---- $0756: take the next two bytes the pointer at $40 points at, and
 *      step the pointer twice. The first byte comes back in A, the second
 *      in Y. 2+6+6+4+6+6+2+4+5 = 41. ---- */
static void spc_0756(void) {
    Spc *spc = spc_cpu();
    spc->y = 0x00;
    set_nz(0x00);
    uint8_t first = spc_read8((uint16_t)(read_dp16(0x40) + spc->y));
    spc->a = first;
    set_nz(first);
    incw(0x40);
    spc_push8(first);                             /* PUSH A */
    spc->a = spc_read8((uint16_t)(read_dp16(0x40) + spc->y));
    set_nz(spc->a);
    incw(0x40);
    spc->y = spc->a;
    set_nz(spc->y);
    spc->a = spc_pop8();                          /* POP A sets no flags */
    spc_finish(41);
}

/* ---- $0994: keep A in $0351+X, its low five bits in $0331+X, and clear
 *      $0330+X. 6+2+6+2+6+5 = 27. ---- */
static void spc_0994(void) {
    Spc *spc = spc_cpu();
    spc_write8((uint16_t)(0x0351 + spc->x), spc->a);
    spc->a &= 0x1F;
    set_nz(spc->a);
    spc_write8((uint16_t)(0x0331 + spc->x), spc->a);
    spc->a = 0x00;
    set_nz(0x00);
    spc_write8((uint16_t)(0x0330 + spc->x), 0x00);
    spc_finish(27);
}

/* CMP on X or Y, which the chip gives the same treatment as on A. */
static uint8_t cmp_x(uint8_t value) {
    Spc *spc = spc_cpu();
    int result = spc->x + (uint8_t)(value ^ 0xff) + 1;
    spc->c = result > 0xff;
    set_nz((uint8_t)result);
    return (uint8_t)result;
}

/* ADC straight onto a byte in memory, which is a different instruction
 * from ADC onto A: the sum goes back where it came from and A is left
 * alone. */
static void adcm(uint16_t dst, uint8_t value) {
    Spc *spc = spc_cpu();
    uint8_t on = spc_read8(dst);
    int result = on + value + (spc->c ? 1 : 0);
    spc->v = (on & 0x80) == (value & 0x80) && (value & 0x80) != (result & 0x80);
    spc->h = ((on & 0xf) + (value & 0xf) + (spc->c ? 1 : 0)) > 0xf;
    spc->c = result > 0xff;
    spc_write8(dst, (uint8_t)result);
    set_nz((uint8_t)result);
}

/* The 16-bit pair: ADDW and SUBW work on YA as one number, with the
 * half-carry taken over twelve bits instead of four. SUBW adds the
 * complement, like its 8-bit brother. */
static void addw_ya(uint16_t value) {
    Spc *spc = spc_cpu();
    uint16_t ya = (uint16_t)(spc->a | (spc->y << 8));
    int result = ya + value;
    spc->v = (ya & 0x8000) == (value & 0x8000) && (value & 0x8000) != (result & 0x8000);
    spc->h = ((ya & 0xfff) + (value & 0xfff)) > 0xfff;
    spc->c = result > 0xffff;
    spc->z = (result & 0xffff) == 0;
    spc->n = (result & 0x8000) != 0;
    spc->a = (uint8_t)result;
    spc->y = (uint8_t)(result >> 8);
}

static void subw_ya(uint16_t operand) {
    Spc *spc = spc_cpu();
    uint16_t value = (uint16_t)(operand ^ 0xffff);
    uint16_t ya = (uint16_t)(spc->a | (spc->y << 8));
    int result = ya + value + 1;
    spc->v = (ya & 0x8000) == (value & 0x8000) && (value & 0x8000) != (result & 0x8000);
    spc->h = ((ya & 0xfff) + (value & 0xfff) + 1) > 0xfff;
    spc->c = result > 0xffff;
    spc->z = (result & 0xffff) == 0;
    spc->n = (result & 0x8000) != 0;
    spc->a = (uint8_t)result;
    spc->y = (uint8_t)(result >> 8);
}

/* MOVW YA,d takes its zero flag from the whole word and its sign from the
 * top bit of it. */
static void movw_ya(uint16_t value) {
    Spc *spc = spc_cpu();
    spc->a = (uint8_t)value;
    spc->y = (uint8_t)(value >> 8);
    spc->z = value == 0;
    spc->n = (value & 0x8000) != 0;
}

/* DIV: YA divided by X, quotient in A and remainder in Y. The chip does it
 * in nine shift-and-subtract steps on a 17-bit register, and the flags it
 * leaves behind -- overflow when the quotient does not fit in a byte, and
 * a half-carry decided before the division even starts -- only come out
 * right if the steps are done the same way, so they are. */
static void div_ya(void) {
    Spc *spc = spc_cpu();
    spc->h = (spc->x & 0xf) <= (spc->y & 0xf);
    int yva = (spc->y << 8) | spc->a;
    int x = spc->x << 9;
    for (int i = 0; i < 9; i++) {
        yva <<= 1;
        yva |= (yva & 0x20000) ? 1 : 0;
        yva &= 0x1ffff;
        if (yva >= x) yva ^= 1;
        if (yva & 1) yva -= x;
        yva &= 0x1ffff;
    }
    spc->y = (uint8_t)(yva >> 9);
    spc->v = (yva & 0x100) != 0;
    spc->a = (uint8_t)(yva & 0xff);
    set_nz(spc->a);
}

/* ---- $0747: the register write of $074F, but only when the mixer is
 *      free. $47 AND $1A decides, and A survives the test on the stack.
 *      PUSH A (4) + MOV A,$47 (3) + AND A,$1A (3) + POP A (4) + BNE: 23
 *      when the branch is taken, and otherwise 16 and then the two writes
 *      of $074F, which land on cycles 20 and 25 here. ---- */
static void spc_0747(void) {
    Spc *spc = spc_cpu();
    spc_push8(spc->a);                                  /* PUSH A */
    uint8_t probe = (uint8_t)(spc_read8(dp(0x47)) & spc_read8(dp(0x1A)));
    set_nz(probe);
    spc->a = spc_pop8();                                /* POP A, no flags */
    if (probe != 0) {
        spc_finish(23);
        return;
    }
    spc_at(19);  spc_read8(0x00F2);
    spc_write8(0x00F2, spc->y);
    spc_at(24);  spc_read8(0x00F3);
    spc_write8(0x00F3, spc->a);
    spc_finish(31);
}

/* ---- $1301: take two bytes from [$22] and spread them over the tables at
 *      $04BC and $04C0, keeping the second in $21 as well.
 *      MOV Y,#$00 (2) + MOV A,[$22]+Y (6) + MOV $04BC+X,A (6) + INC Y (2)
 *      + MOV A,[$22]+Y (6) + MOV $21,A (4) + MOV $04C0+X,A (6)
 *      + RET (5) = 37. ---- */
static void spc_1301(void) {
    Spc *spc = spc_cpu();
    spc->y = 0x00;
    set_nz(0x00);
    spc->a = spc_read8((uint16_t)(read_dp16(0x22) + spc->y));
    set_nz(spc->a);
    spc_write8((uint16_t)(0x04BC + spc->x), spc->a);
    spc->y = (uint8_t)(spc->y + 1);
    set_nz(spc->y);
    spc->a = spc_read8((uint16_t)(read_dp16(0x22) + spc->y));
    set_nz(spc->a);
    spc_write8(dp(0x21), spc->a);
    spc_write8((uint16_t)(0x04C0 + spc->x), spc->a);
    spc_finish(37);
}

/* ---- $13D5: open a voice slot -- A into $02B0, the word at $20 into
 *      $02A1 and $02C1 with its high byte also kept in $B1+X, and $02B1
 *      cleared.
 *      6 + 3 + 6 + 3 + 5 + 6 + 2 + 6 + RET (5) = 42. ---- */
static void spc_13D5(void) {
    Spc *spc = spc_cpu();
    spc_write8((uint16_t)(0x02B0 + spc->x), spc->a);
    spc->a = spc_read8(dp(0x20));
    set_nz(spc->a);
    spc_write8((uint16_t)(0x02A1 + spc->x), spc->a);
    spc->a = spc_read8(dp(0x21));
    set_nz(spc->a);
    spc_write8(dp((uint8_t)(0xB1 + spc->x)), spc->a);
    spc_write8((uint16_t)(0x02C1 + spc->x), spc->a);
    spc->a = 0x00;
    set_nz(0x00);
    spc_write8((uint16_t)(0x02B1 + spc->x), 0x00);
    spc_finish(42);
}

/* ---- $2707: four fixed bytes into $04D1..$04D4, the settings of the
 *      gnat-attack jingle. Four times MOV A,#i (2) + MOV !a,A (5), plus
 *      RET (5) = 33. ---- */
static void spc_2707(void) {
    Spc *spc = spc_cpu();
    spc->a = 0x7E;  set_nz(0x7E);  spc_write8(0x04D3, 0x7E);
    spc->a = 0x10;  set_nz(0x10);  spc_write8(0x04D2, 0x10);
    spc->a = 0x0F;  set_nz(0x0F);  spc_write8(0x04D1, 0x0F);
    spc->a = 0x23;  set_nz(0x23);  spc_write8(0x04D4, 0x23);
    spc_finish(33);
}

/* ---- $1170: turn the low three bits of A into a table entry at $10B3 and
 *      fold it together with $20, which is stepped back, masked and
 *      doubled on the way. X comes out holding the result and A the byte
 *      at $2E.
 *      2 + 2 + 5 + 4 + 5 + 4 + 3 + 2 + 3 + RET (5) = 35. ---- */
static void spc_1170(void) {
    Spc *spc = spc_cpu();
    spc->a &= 0x07;              set_nz(spc->a);
    spc->y = spc->a;             set_nz(spc->y);
    spc->a = spc_read8((uint16_t)(0x10B3 + spc->y));
    set_nz(spc->a);
    uint16_t at = dp(0x20);
    uint8_t v = (uint8_t)(spc_read8(at) - 1);           /* DEC $20 */
    spc_write8(at, v);           set_nz(v);
    v = (uint8_t)(spc_read8(at) & 0xF8);                /* AND $20,#$F8 */
    spc_write8(at, v);           set_nz(v);
    v = spc_read8(at);                                  /* ASL $20 */
    spc->c = (v & 0x80) != 0;
    v = (uint8_t)(v << 1);
    spc_write8(at, v);           set_nz(v);
    spc->a |= spc_read8(at);     set_nz(spc->a);        /* OR A,$20 */
    spc->x = spc->a;             set_nz(spc->x);
    spc->a = spc_read8(dp(0x2E));
    set_nz(spc->a);
    spc_finish(35);
}

/* ---- $140B..$141C: fill a voice's four table entries from A, the byte
 *      pushed by the caller and the word at $20. Two entry points share
 *      it, $1403 and $1408, which differ only in the byte that goes into
 *      $0290+X. 34 cycles of its own. ---- */
static void tail_140B(void) {
    Spc *spc = spc_cpu();
    spc_write8((uint16_t)(0x0290 + spc->x), spc->a);
    spc->a = spc_pop8();                                /* POP A, no flags */
    spc_write8((uint16_t)(0x0281 + spc->x), spc->a);
    spc->a = spc_read8(dp(0x20));
    set_nz(spc->a);
    spc_write8((uint16_t)(0x0280 + spc->x), spc->a);
    spc->a = spc_read8(dp(0x21));
    set_nz(spc->a);
    spc_write8((uint16_t)(0x0291 + spc->x), spc->a);
}

/* ---- $1403: the above with a 1 in $0290+X.
 *      PUSH A (4) + MOV A,#$01 (2) + BRA (4) + 34 + RET (5) = 49. ---- */
static void spc_1403(void) {
    Spc *spc = spc_cpu();
    spc_push8(spc->a);
    spc->a = 0x01;
    set_nz(0x01);
    tail_140B();
    spc_finish(49);
}

/* ---- $1408: the same with a 0, and without the branch.
 *      PUSH A (4) + MOV A,#$00 (2) + 34 + RET (5) = 45. ---- */
static void spc_1408(void) {
    Spc *spc = spc_cpu();
    spc_push8(spc->a);
    spc->a = 0x00;
    set_nz(0x00);
    tail_140B();
    spc_finish(45);
}

/* ---- $0E1F: four multiplications in a row, each feeding the next its
 *      high byte: $59 by A, then by $0210+X, then by $0301+X, then the
 *      result by itself, and the high byte of that goes to $0321+X. The
 *      chip's MUL is unsigned and keeps the product in YA.
 *      3 + 9 + 5 + 9 + 5 + 9 + 2 + 9 + 2 + 6 + RET (5) = 64. ---- */
static void spc_0E1F(void) {
    Spc *spc = spc_cpu();
    spc->y = spc_read8(dp(0x59));
    set_nz(spc->y);
    mul_ya();
    spc->a = spc_read8((uint16_t)(0x0210 + spc->x));  set_nz(spc->a);
    mul_ya();
    spc->a = spc_read8((uint16_t)(0x0301 + spc->x));  set_nz(spc->a);
    mul_ya();
    spc->a = spc->y;                                  set_nz(spc->a);
    mul_ya();
    spc->a = spc->y;                                  set_nz(spc->a);
    spc_write8((uint16_t)(0x0321 + spc->x), spc->a);
    spc_finish(64);
}

/* ---- $063B: the handshake with the main processor. It reads the port at
 *      $00F4+X twice and only believes the value when both reads agree,
 *      because the other processor can write it in between.
 *
 *      That "in between" is the whole point, and it is why this routine is
 *      registered in six pieces instead of one. apu_runCycles() runs whole
 *      instructions of the sound chip: the main processor gets its turn
 *      only at an instruction boundary. A translated routine counts as one
 *      instruction, so a routine of 56 cycles in one piece leaves the other
 *      processor no moment to write the port -- the two reads then always
 *      agree and the check can never fail. Translated whole, this routine
 *      changed the sound from sample 512082 of the music scenario onwards,
 *      and the port log showed why: one call that retried in the chip's own
 *      run did not retry here, and answered $01 where the chip answered
 *      $00, fourteen cycles early.
 *
 *      So the boundaries around the port accesses stay boundaries. Each
 *      piece ends by handing the chip the next address, which gives the
 *      main processor exactly the openings it had.
 *
 *      9 + 5 + (5 + 2) + 5 + 6 + 24 = 56, and every retry costs 14 more.
 *      ---- */
static void spc_063B(void) {                   /* $063B: remember the old value */
    Spc *spc = spc_cpu();
    spc->a = spc_read8((uint16_t)(0x04A4 + spc->x));
    set_nz(spc->a);
    spc_write8(dp(0x20), spc->a);
    spc_at(9);
    spc_jump(0x0640);
}

static void spc_0640(void) {                   /* MOV A,!$00F4+X */
    Spc *spc = spc_cpu();
    spc_at(4);
    spc->a = spc_read8((uint16_t)(0x00F4 + spc->x));
    set_nz(spc->a);
    spc_jump(0x0643);
}

static void spc_0643(void) {                   /* CMP A,!$00F4+X + BNE $0640 */
    Spc *spc = spc_cpu();
    spc_at(4);
    uint8_t again = spc_read8((uint16_t)(0x00F4 + spc->x));
    if (cmp_a(again) != 0) {                   /* it moved: read it again */
        spc_at(9);
        spc_jump(0x0640);
        return;
    }
    spc_at(7);
    spc_jump(0x0648);
}

static void spc_0648(void) {                   /* MOV $00+X,A */
    Spc *spc = spc_cpu();
    spc_write8(dp(spc->x), spc->a);
    spc_at(5);
    spc_jump(0x064A);
}

static void spc_064A(void) {                   /* MOV !$00F4+X,A: the answer */
    Spc *spc = spc_cpu();
    uint16_t port = (uint16_t)(0x00F4 + spc->x);
    spc_at(4);  spc_read8(port);               /* a store reads first */
    spc_write8(port, spc->a);
    spc_at(6);
    spc_jump(0x064D);
}

static void spc_064D(void) {                   /* keep it, and flag a change */
    Spc *spc = spc_cpu();
    spc_write8((uint16_t)(0x04A4 + spc->x), spc->a);
    if (cmp_a(spc_read8(dp(0x20))) == 0) {     /* the same as last time */
        spc->a = 0x00;
        set_nz(0x00);
    }
    spc_write8((uint16_t)(0x04A0 + spc->x), spc->a);
    spc_finish(24);
}

/* ---- $1395: count down the timer at $0491 and, when it reaches zero,
 *      either hand $076C a 2 or reset the chip's own ports through $00F1
 *      and start the driver again. Only the first step of this runs in any
 *      scenario of the tour -- the counter is never at zero there -- so
 *      the rest is translated from the code and not yet confirmed by a
 *      sample stream. The write to $00F1 clears the communication ports,
 *      so it is placed on its cycle.
 *      15 when the counter is already zero, 24 when it only steps down,
 *      43 through $076C and 55 through the restart. ---- */
static void spc_1395(void) {
    Spc *spc = spc_cpu();
    spc->a = spc_read8(0x0491);
    set_nz(spc->a);
    if (cmp_a(0x00) == 0) {                  /* CMP A,#$00 + BEQ */
        spc_finish(15);
        return;
    }
    spc->a--;                                /* DEC A */
    set_nz(spc->a);
    spc_write8(0x0491, spc->a);              /* a store sets no flags */
    if (spc->a != 0) {
        spc_finish(24);
        return;
    }
    spc->a = spc_read8(0x0492);
    set_nz(spc->a);
    if (cmp_a(0x02) == 0) {                  /* the counter says: hand it over */
        spc->a = 0x02;
        set_nz(0x02);
        spc_at(33);
        spc_call(0x076C);
        spc_finish(43);
        return;
    }
    spc->a = 0x31;                           /* timer 0 on, both port pairs cleared */
    set_nz(0x31);
    spc_at(32);  spc_read8(0x00F1);
    spc_write8(0x00F1, 0x31);
    spc_at(40);  spc_call(0x1211);
    spc_at(48);  spc_call(0x122C);
    spc_finish(55);
}

/* ---- $23CB: when $04 stands at $1C, hand $076C a 2.
 *      3 + 2 + BNE, so 14 when it is anything else, and 22 plus the callee
 *      when it is not. The equal path never runs in the tour. ---- */
static void spc_23CB(void) {
    Spc *spc = spc_cpu();
    spc->a = spc_read8(dp(0x04));
    set_nz(spc->a);
    if (cmp_a(0x1C) != 0) {
        spc_finish(14);
        return;
    }
    spc->a = 0x02;
    set_nz(0x02);
    spc_at(15);
    spc_call(0x076C);
    spc_finish(22);
}

/* ---- $13C6: when $0493 holds anything, clear the word at $52 and be
 *      done; when it is zero, work out $20 minus $53 and run it through
 *      $0B85, leaving the answer in $56. Only the first path runs in the
 *      tour. 25 cycles that way, 48 plus the callee the other. ---- */
static void spc_13C6(void) {
    Spc *spc = spc_cpu();
    spc->a = spc_read8(0x0493);
    set_nz(spc->a);
    spc->y = spc->a;
    set_nz(spc->y);
    if (spc->y != 0) {                       /* BNE -> $13C3 -> JMP $09F9 */
        spc->a = 0x00;
        set_nz(0x00);
        spc_read8(dp(0x52));                 /* MOVW $52,YA reads the low byte */
        spc_write8(dp(0x52), spc->a);
        spc_write8(dp(0x53), spc->y);        /* and sets no flags */
        spc_finish(25);
        return;
    }
    spc_write8(dp(0x54), spc->a);
    spc->a = spc_read8(dp(0x20));
    set_nz(spc->a);
    spc_write8(dp(0x55), spc->a);
    spc->c = true;                           /* $0A05: SETC */
    sbc_a(spc_read8(dp(0x53)));
    spc->x = spc_read8(dp(0x54));
    set_nz(spc->x);
    spc_at(36);
    spc_call(0x0B85);
    spc_read8(dp(0x56));
    spc_write8(dp(0x56), spc->a);
    spc_write8(dp(0x57), spc->y);
    spc_finish(48);
}

/* ---- $0B62..$0B78: fold A into seven bits, keep it at $0380+X, take
 *      $0361+X off it and run the pair through $0B85, whose answer goes to
 *      $0370+X and $0371+X. Note that PUSH Y / POP X moves the byte from
 *      $A0+X into X, so the three stores that follow use the new index.
 *      `at` is the cycle the block starts on, which differs between its
 *      two entry points. 49 cycles of its own. ---- */
static void tail_0B62(unsigned at) {
    Spc *spc = spc_cpu();
    spc->a &= 0x7F;
    set_nz(spc->a);
    spc_write8((uint16_t)(0x0380 + spc->x), spc->a);
    spc->c = true;
    sbc_a(spc_read8((uint16_t)(0x0361 + spc->x)));
    spc->y = spc_read8(dp((uint8_t)(0xA0 + spc->x)));
    set_nz(spc->y);
    spc_push8(spc->y);                                  /* PUSH Y */
    spc->x = spc_pop8();                                /* POP X, no flags */
    spc_at(at + 33);
    spc_call(0x0B85);
    spc_write8((uint16_t)(0x0370 + spc->x), spc->a);
    spc->a = spc->y;
    set_nz(spc->a);
    spc_write8((uint16_t)(0x0371 + spc->x), spc->a);
}

/* ---- $0B62: that block on its own. 49 + RET (5) = 54. ---- */
static void spc_0B62(void) {
    tail_0B62(0);
    spc_finish(54);
}

/* ---- $0B42: when the voice at $A0+X is idle and its stream is sitting on
 *      an $F9 command, pull three bytes off the stream, add them up and
 *      run the result through the block at $0B62. The chip never gets
 *      there in any scenario of the tour -- either the voice is busy or the
 *      byte is not $F9 -- so everything past the second branch is
 *      translated from the code and not yet confirmed by a sample stream.
 *      13 when the voice is busy, 23 when the byte is something else,
 *      and 122 plus four callees down the long way. ---- */
static void spc_0B42(void) {
    Spc *spc = spc_cpu();
    spc->a = spc_read8(dp((uint8_t)(0xA0 + spc->x)));
    set_nz(spc->a);
    if (spc->a != 0) {
        spc_finish(13);
        return;
    }
    spc->a = spc_read8(read_dp16((uint8_t)(0x30 + spc->x)));   /* MOV A,[$30+X] */
    set_nz(spc->a);
    if (cmp_a(0xF9) != 0) {
        spc_finish(23);
        return;
    }
    spc_at(22);  spc_call(0x0933);
    spc_at(30);  spc_call(0x0931);
    spc_write8(dp((uint8_t)(0xA1 + spc->x)), spc->a);
    spc_at(43);  spc_call(0x0931);
    spc_write8(dp((uint8_t)(0xA0 + spc->x)), spc->a);
    spc_at(56);  spc_call(0x0931);
    spc->c = false;                                      /* CLRC */
    adc_a(spc_read8(dp(0x50)));
    adc_a(spc_read8((uint16_t)(0x02F0 + spc->x)));
    tail_0B62(68);
    spc_finish(122);
}

/* ---- $1430: clear $0480..$04FF with whatever is in A, then set the four
 *      bytes of the gnat-attack jingle through $2707. The loop runs X from
 *      $80 up until it wraps to zero, so 128 times.
 *      2 + 128 * (6 + 2 + 2) + 127 branches taken (4) + 1 not taken (2)
 *      + CALL (8) + RET (5) = 1805. ---- */
static void spc_1430(void) {
    Spc *spc = spc_cpu();
    spc->x = 0x80;
    set_nz(0x80);
    do {
        spc_write8((uint16_t)(0x0400 + spc->x), spc->a);
        spc->x = (uint8_t)(spc->x + 1);
        set_nz(spc->x);
        cmp_x(0x00);
    } while (spc->x != 0x00);
    spc_at(1798);
    spc_call(0x2707);
    spc_finish(1805);
}

/* ---- $0B85: divide, in sixteen bits. The sign is taken out of the sum
 *      first -- NOTC and ROR $12 push the inverted carry into bit 7 of $12
 *      and keep the old bit 0 as the new carry, and A is negated when the
 *      result came out negative -- and then two DIVs do the work, the
 *      first for the high half with Y zeroed and the second for the low
 *      half with A zeroed. $44 goes into X on the way out.
 *      The routine does not end here: it walks into $0B97, which is
 *      translated as a routine of its own because other code calls it.
 *      3 + 4 + branch, which is 11 when the sum was positive and 13 when
 *      it had to be negated, and 39 after that. ---- */
static void spc_0B85(void) {
    Spc *spc = spc_cpu();
    spc->c = !spc->c;                                   /* NOTC */
    uint16_t at = dp(0x12);                             /* ROR $12 */
    uint8_t val = spc_read8(at);
    bool new_c = (val & 1) != 0;
    val = (uint8_t)((val >> 1) | (spc->c ? 0x80 : 0x00));
    spc->c = new_c;
    spc_write8(at, val);
    set_nz(val);
    unsigned used = 11;
    if (spc->n) {                                       /* BPL falls through */
        spc->a ^= 0xFF;
        set_nz(spc->a);
        spc->a = (uint8_t)(spc->a + 1);
        set_nz(spc->a);
        used = 13;
    }
    spc->y = 0x00;
    set_nz(0x00);
    div_ya();
    spc_push8(spc->a);
    spc->a = 0x00;
    set_nz(0x00);
    div_ya();
    spc->y = spc_pop8();                                /* POP Y, no flags */
    spc->x = spc_read8(dp(0x44));
    set_nz(spc->x);
    spc_at(used + 39);
    spc_jump(0x0B97);
}

/* ---- $0DE9: mark $13 as busy, hand Y to $0B97 through $12, and then
 *      scale: the high byte of Y times $51 becomes a word at $14, the
 *      pushed Y times $51 is added to it, and $0DFF -- which is translated
 *      as a routine of its own -- adds the word at $10 and puts the answer
 *      back. 62 cycles of its own up to there. ---- */
static void spc_0DE9(void) {
    Spc *spc = spc_cpu();
    uint16_t at = dp(0x13);                             /* SET1 $13.7 */
    spc_write8(at, (uint8_t)(spc_read8(at) | 0x80));
    spc_write8(dp(0x12), spc->y);                       /* MOV $12,Y */
    spc_at(14);
    spc_call(0x0B97);
    spc_push8(spc->y);
    spc->y = spc_read8(dp(0x51));
    set_nz(spc->y);
    mul_ya();
    spc_write8(dp(0x14), spc->y);                       /* MOV $14,Y */
    spc_write8(dp(0x15), 0x00);                         /* MOV $15,#$00 */
    spc->y = spc_read8(dp(0x51));
    set_nz(spc->y);
    spc->a = spc_pop8();                                /* POP A, no flags */
    mul_ya();
    addw_ya(read_dp16(0x14));
    spc_at(62);
    spc_jump(0x0DFF);
}

/* ---- $091F: not a routine that returns, but the driver's jump table. It
 *      doubles A into an index, pushes the two bytes at $0AE1+Y and
 *      $0AE2+Y -- low byte last, so the RET at the end pops them as an
 *      address -- and goes there. Which is why the RET of this routine
 *      does not come back to its caller: the routine it dispatches to
 *      returns in its place.
 *      Before the jump it loads the byte at $0B7F+Y; when that is zero it
 *      goes straight to the RET (44 cycles), and otherwise it walks into
 *      $0931, which is translated as a routine of its own, at cycle 35.
 *      ---- */
static void spc_091F(void) {
    Spc *spc = spc_cpu();
    spc->c = (spc->a & 0x80) != 0;                      /* ASL A */
    spc->a = (uint8_t)(spc->a << 1);
    set_nz(spc->a);
    spc->y = spc->a;
    set_nz(spc->y);
    spc->a = spc_read8((uint16_t)(0x0AE2 + spc->y));    /* the target's high byte */
    set_nz(spc->a);
    spc_push8(spc->a);
    spc->a = spc_read8((uint16_t)(0x0AE1 + spc->y));    /* and its low byte */
    set_nz(spc->a);
    spc_push8(spc->a);
    spc->a = spc->y;
    set_nz(spc->a);
    spc->c = (spc->a & 1) != 0;                         /* LSR A */
    spc->a >>= 1;
    set_nz(spc->a);
    spc->y = spc->a;
    set_nz(spc->y);
    spc->a = spc_read8((uint16_t)(0x0B7F + spc->y));
    set_nz(spc->a);
    if (spc->a == 0) {                                  /* BEQ $0939 */
        spc->y = spc->a;
        set_nz(spc->y);
        spc_finish(44);
        return;
    }
    spc_at(35);
    spc_jump(0x0931);
}

/* ---- $0C94: add a stretch of bytes at [$16] onto the ones at [$14],
 *      either one byte or two, and the branch that decides which tests the
 *      zero flag as the caller left it -- nothing in this routine sets it
 *      before the branch. X becomes the offset through PUSH X / POP Y.
 *      With the flag clear it steps $16 by $10 and runs the pair through
 *      $0CAE twice, once by calling it and once by walking into it. With
 *      the flag set it steps $16 by $1F, writes a zero byte and adds only
 *      the second, which is the tail of $0CAE written out here because the
 *      branch lands in the middle of it.
 *      60 cycles that way; 39 up to the walk-in the other. ---- */
static void spc_0C94(void) {
    Spc *spc = spc_cpu();
    spc_write8(dp(0x14), spc->a);                       /* MOVW $14,YA */
    spc_write8(dp(0x15), spc->y);
    spc_write8(dp(0x16), spc->a);                       /* MOVW $16,YA */
    spc_write8(dp(0x17), spc->y);
    spc_push8(spc->x);
    spc->y = spc_pop8();                                /* POP Y, no flags */
    spc->c = false;                                     /* CLRC */
    if (spc->z) {                                       /* BNE is not taken */
        adcm(dp(0x16), 0x1F);
        spc->a = 0x00;
        set_nz(0x00);
        spc_write8((uint16_t)(read_dp16(0x14) + spc->y), spc->a);
        spc->y = (uint8_t)(spc->y + 1);
        set_nz(spc->y);
        adc_a(spc_read8((uint16_t)(read_dp16(0x16) + spc->y)));
        spc_write8((uint16_t)(read_dp16(0x14) + spc->y), spc->a);
        spc_finish(60);
        return;
    }
    adcm(dp(0x16), 0x10);
    spc_at(35);
    spc_call(0x0CAE);
    spc->y = (uint8_t)(spc->y + 1);
    set_nz(spc->y);
    spc_at(39);
    spc_jump(0x0CAE);
}

/* CMP on Y. */
static uint8_t cmp_y(uint8_t value) {
    Spc *spc = spc_cpu();
    int result = spc->y + (uint8_t)(value ^ 0xff) + 1;
    spc->c = result > 0xff;
    set_nz((uint8_t)result);
    return (uint8_t)result;
}

/* TSET1 and TCLR1 set the bits of A in a byte, or clear them, and leave
 * behind the flags of a comparison between A and that byte -- sign and
 * zero only, not carry. */
static void tset1(uint16_t adr, bool clear) {
    Spc *spc = spc_cpu();
    uint8_t val = spc_read8(adr);
    spc_read8(adr);                                /* the chip reads it twice */
    set_nz((uint8_t)(spc->a + (uint8_t)(val ^ 0xff) + 1));
    spc_write8(adr, clear ? (uint8_t)(val & ~spc->a) : (uint8_t)(val | spc->a));
}

/* The two registers the mixer is addressed through: $00F2 takes the
 * register number and $00F3 the value. The mixer reads them on its own
 * clock, so both writes go on the cycle the chip makes them -- `at` is the
 * cycle the first of the two instructions starts on. Each is a store, so
 * it reads its destination one cycle before it writes. */
static void dsp_write_pair(unsigned at, uint8_t reg, uint8_t value) {
    spc_at(at + 3);  spc_read8(0x00F2);
    spc_write8(0x00F2, reg);
    spc_at(at + 8);  spc_read8(0x00F3);
    spc_write8(0x00F3, value);
}

/* ---- $093B: one store, and then on into $093E, which other code calls on
 *      its own. ---- */
static void spc_093B(void) {
    Spc *spc = spc_cpu();
    spc_write8((uint16_t)(0x0211 + spc->x), spc->a);
    spc_at(6);
    spc_jump(0x093E);
}

/* ---- $093E: set a voice's sample pointer. A is turned into an index into
 *      the sample directory -- six bytes an entry, so a MUL by 6 and then
 *      $6E00 added on -- and four bytes from there go into the mixer
 *      through $00F2/$00F3, after which the last two are kept at $0220+X
 *      and $0221+X.
 *      A negative A is first brought into range against $5F, and when
 *      $1A AND $47 says the voice is spoken for the routine does nothing
 *      but return. The branch at $0964 has a second side that sets a bit
 *      in $48 and $49 instead of clearing one, and enters the write loop
 *      one instruction later; that side runs in none of the scenarios of
 *      the tour and is translated from the code alone.
 *      The cycles are counted along the way rather than written out, as
 *      this routine has too many paths for one number. ---- */
static void spc_093E(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->y = spc->a;  set_nz(spc->y);                       t += 2;
    if (spc->n) {                                  /* BPL falls through */
        t += 2;
        spc->c = true;                                      t += 2;
        sbc_a(0xCA);                                        t += 2;
        spc->c = false;                                     t += 2;
        adc_a(spc_read8(dp(0x5F)));                         t += 3;
    } else {
        t += 4;
    }
    spc->y = 0x06;  set_nz(0x06);                           t += 2;
    mul_ya();                                               t += 9;
    spc_write8(dp(0x14), spc->a);                  /* MOVW $14,YA */
    spc_write8(dp(0x15), spc->y);                           t += 5;
    spc->c = false;                                         t += 2;
    adcm(dp(0x14), 0x00);                                   t += 5;
    adcm(dp(0x15), 0x6E);                                   t += 5;
    spc->a = spc_read8(dp(0x1A));   set_nz(spc->a);         t += 3;
    spc->a &= spc_read8(dp(0x47));  set_nz(spc->a);         t += 3;
    if (spc->a != 0) {                             /* the voice is busy */
        spc_finish(t + 4 + 5);
        return;
    }
    t += 2;
    spc_push8(spc->x);                                      t += 4;
    spc->a = spc->x;  set_nz(spc->a);                       t += 2;
    spc->a = (uint8_t)((spc->a >> 4) | (spc->a << 4));      /* XCN */
    set_nz(spc->a);                                         t += 5;
    spc->c = (spc->a & 1) != 0;  spc->a >>= 1;              /* LSR A */
    set_nz(spc->a);                                         t += 2;
    spc->a |= 0x04;  set_nz(spc->a);                        t += 2;
    spc->x = spc->a;  set_nz(spc->x);                       t += 2;
    spc->y = 0x00;  set_nz(0x00);                           t += 2;
    spc->a = spc_read8((uint16_t)(read_dp16(0x14) + spc->y));
    set_nz(spc->a);                                         t += 6;
    bool midway;                                   /* the cold side starts a
                                                    * step further in */
    if (spc->n) {                                  /* BPL falls through */
        t += 2;
        spc->a &= 0x1F;  set_nz(spc->a);                    t += 2;
        {   uint16_t at = dp(0x48);                /* AND $48,#$20 */
            uint8_t v = (uint8_t)(spc_read8(at) & 0x20);
            spc_write8(at, v);  set_nz(v);         }        t += 5;
        tset1(0x0048, false);                               t += 6;
        {   uint16_t at = dp(0x49);                /* OR $49,$47 */
            uint8_t v = (uint8_t)(spc_read8(at) | spc_read8(dp(0x47)));
            spc_write8(at, v);  set_nz(v);         }        t += 6;
        spc->a = spc->y;  set_nz(spc->a);                   t += 2;
        t += 4;                                    /* BRA $097B */
        midway = true;
    } else {
        t += 4;
        spc->a = spc_read8(dp(0x47));  set_nz(spc->a);      t += 3;
        tset1(0x0049, true);                                t += 6;
        midway = false;
    }
    for (;;) {
        if (!midway) {                             /* $0979 */
            spc->a = spc_read8((uint16_t)(read_dp16(0x14) + spc->y));
            set_nz(spc->a);                                 t += 6;
        }
        midway = false;
        dsp_write_pair(t, spc->x, spc->a);                  t += 10;
        spc->x = (uint8_t)(spc->x + 1);  set_nz(spc->x);    t += 2;
        spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);    t += 2;
        cmp_y(0x04);                                        t += 2;
        if (spc->y == 0x04) { t += 2; break; }
        t += 4;
    }
    spc->x = spc_pop8();                                    t += 4;
    spc->a = spc_read8((uint16_t)(read_dp16(0x14) + spc->y));
    set_nz(spc->a);                                         t += 6;
    spc_write8((uint16_t)(0x0221 + spc->x), spc->a);        t += 6;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);        t += 2;
    spc->a = spc_read8((uint16_t)(read_dp16(0x14) + spc->y));
    set_nz(spc->a);                                         t += 6;
    spc_write8((uint16_t)(0x0220 + spc->x), spc->a);        t += 6;
    spc_finish(t + 5);
}

/* ---- $0AEA: set a voice's volume. It first asks the mixer what register
 *      $7D holds and only does the work when that is not already the value
 *      wanted, which means reading $00F3 -- so that read goes on its own
 *      cycle too, like the writes. Then four registers from the table at
 *      $0E65 are cleared, two volumes are handed to $074F, and the routine
 *      walks out through $074F with a third.
 *      The side of the branch at $0AFC that adds $4C onto A runs in none
 *      of the scenarios of the tour. ---- */
static void spc_0AEA(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_write8(dp(0x4D), spc->a);                           t += 4;
    spc->y = 0x7D;  set_nz(0x7D);                           t += 2;
    spc_at(t + 3);  spc_read8(0x00F2);             /* MOV !$00F2,Y */
    spc_write8(0x00F2, spc->y);                             t += 5;
    spc_at(t + 3);                                 /* MOV A,!$00F3 */
    spc->a = spc_read8(0x00F3);  set_nz(spc->a);            t += 4;
    uint8_t same = cmp_a(spc_read8(dp(0x4D)));              t += 3;
    if (same != 0) {                               /* BEQ falls through */
        t += 2;
        spc->a &= 0x0F;  set_nz(spc->a);                    t += 2;
        spc->a ^= 0xFF;  set_nz(spc->a);                    t += 2;
        if ((spc_read8(dp(0x4C)) & 0x80) != 0) {   /* BBC 7 falls through */
            t += 5;
            spc->c = false;                                 t += 2;
            adc_a(spc_read8(dp(0x4C)));                     t += 3;
        } else {
            t += 7;
        }
        spc_write8(dp(0x4C), spc->a);                       t += 4;
        spc->y = 0x04;  set_nz(0x04);                       t += 2;
        for (;;) {                                 /* clear four registers */
            spc->a = spc_read8((uint16_t)(0x0E65 + spc->y));
            set_nz(spc->a);                                 t += 5;
            spc_at(t + 3);  spc_read8(0x00F2);     /* MOV !$00F2,A */
            spc_write8(0x00F2, spc->a);                     t += 5;
            spc->a = 0x00;  set_nz(0x00);                   t += 2;
            spc_at(t + 3);  spc_read8(0x00F3);     /* MOV !$00F3,A */
            spc_write8(0x00F3, spc->a);                     t += 5;
            spc->y = (uint8_t)(spc->y - 1);        /* DBNZ Y sets no flags */
            if (spc->y == 0) { t += 4; break; }
            t += 6;
        }
        spc->a = spc_read8(dp(0x48));  set_nz(spc->a);      t += 3;
        spc->a |= 0x20;  set_nz(spc->a);                    t += 2;
        spc->y = 0x6C;  set_nz(0x6C);                       t += 2;
        spc_at(t + 6);  spc_call(0x074F);                   t += 8;
        spc->a = spc_read8(dp(0x4D));  set_nz(spc->a);      t += 3;
        spc->y = 0x7D;  set_nz(0x7D);                       t += 2;
        spc_at(t + 6);  spc_call(0x074F);                   t += 8;
    } else {
        t += 4;
    }
    for (int i = 0; i < 3; i++) {                  /* ASL A, three times */
        spc->c = (spc->a & 0x80) != 0;
        spc->a = (uint8_t)(spc->a << 1);
        set_nz(spc->a);                                     t += 2;
    }
    spc->a ^= 0xFF;  set_nz(spc->a);                        t += 2;
    spc->c = true;                                          t += 2;
    adc_a(0x6C);                                            t += 2;
    spc->y = 0x6D;  set_nz(0x6D);                           t += 2;
    spc_at(t + 3);                                 /* JMP $074F */
    spc_jump(0x074F);
}

/* ---- $0C53: step a voice's pitch towards its target, once for each of
 *      the two bytes the pitch is made of. $12 counts the two passes and
 *      the loop ends when its bit 1 comes up. Each pass takes the distance
 *      between the entries at $0E31+Y and $0E32+Y, scales it by $10 and
 *      by the voice's own two bytes at $0321+X and $0351+X, negates it
 *      when the shift carried, and hands the result to $0747, which puts
 *      it in the mixer when the mixer is free. What is left is taken off
 *      the word at $10.
 *      The extra shift at $0C77 only happens when bit 0 of $12 is set.
 *      ---- */
static void spc_0C53(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = spc->x;  set_nz(spc->a);                       t += 2;
    spc->a = (uint8_t)((spc->a >> 4) | (spc->a << 4));      /* XCN */
    set_nz(spc->a);                                         t += 5;
    spc->c = (spc->a & 1) != 0;  spc->a >>= 1;              /* LSR A */
    set_nz(spc->a);                                         t += 2;
    spc_write8(dp(0x12), spc->a);                           t += 4;
    for (;;) {
        spc->y = spc_read8(dp(0x11));  set_nz(spc->y);      t += 3;
        spc->a = spc_read8((uint16_t)(0x0E32 + spc->y));
        set_nz(spc->a);                                     t += 5;
        spc->c = true;                                      t += 2;
        sbc_a(spc_read8((uint16_t)(0x0E31 + spc->y)));      t += 5;
        spc->y = spc_read8(dp(0x10));  set_nz(spc->y);      t += 3;
        mul_ya();                                           t += 9;
        spc->a = spc->y;  set_nz(spc->a);                   t += 2;
        spc->y = spc_read8(dp(0x11));  set_nz(spc->y);      t += 3;
        spc->c = false;                                     t += 2;
        adc_a(spc_read8((uint16_t)(0x0E31 + spc->y)));      t += 5;
        spc->y = spc->a;  set_nz(spc->y);                   t += 2;
        spc->a = spc_read8((uint16_t)(0x0321 + spc->x));
        set_nz(spc->a);                                     t += 5;
        mul_ya();                                           t += 9;
        spc->a = spc_read8((uint16_t)(0x0351 + spc->x));
        set_nz(spc->a);                                     t += 5;
        spc->c = (spc->a & 0x80) != 0;                      /* ASL A */
        spc->a = (uint8_t)(spc->a << 1);
        set_nz(spc->a);                                     t += 2;
        if ((spc_read8(dp(0x12)) & 0x01) != 0) {   /* BBC 0 falls through */
            t += 5;
            spc->c = (spc->a & 0x80) != 0;                  /* ASL A again */
            spc->a = (uint8_t)(spc->a << 1);
            set_nz(spc->a);                                 t += 2;
        } else {
            t += 7;
        }
        spc->a = spc->y;  set_nz(spc->a);                   t += 2;
        if (spc->c) {                              /* BCC falls through */
            t += 2;
            spc->a ^= 0xFF;  set_nz(spc->a);                t += 2;
            spc->a = (uint8_t)(spc->a + 1);  set_nz(spc->a);
                                                            t += 2;
        } else {
            t += 4;
        }
        spc->y = spc_read8(dp(0x12));  set_nz(spc->y);      t += 3;
        spc_at(t + 6);  spc_call(0x0747);                   t += 8;
        spc->y = 0x14;  set_nz(0x14);                       t += 2;
        spc->a = 0x00;  set_nz(0x00);                       t += 2;
        subw_ya(read_dp16(0x10));                           t += 5;
        spc_write8(dp(0x10), spc->a);              /* MOVW $10,YA */
        spc_write8(dp(0x11), spc->y);                       t += 5;
        {   uint16_t at = dp(0x12);                /* INC $12 */
            uint8_t v = (uint8_t)(spc_read8(at) + 1);
            spc_write8(at, v);  set_nz(v);         }        t += 4;
        if ((spc_read8(dp(0x12)) & 0x02) != 0) { t += 5; break; }
        t += 7;
    }
    spc_finish(t + 5);
}

/* CBNE compares A with a byte and branches, and leaves the flags alone --
 * the only instruction here that compares without saying so. */
static bool cbne(uint16_t adr) {
    Spc *spc = spc_cpu();
    uint8_t value = (uint8_t)(spc_read8(adr) ^ 0xff);
    return (uint8_t)(spc->a + value + 1) != 0;
}

/* ---- $1109: the body three entry points share. $10CF, $10E3 and $10F7
 *      each set their own constants and come here. It copies them into the
 *      tables at $04D5..$04DF, works out an index from X, and then looks at
 *      two bytes of the voice's own table in turn: the first at $04B0+X and,
 *      if that is zero or not below the limit at $04D0+X, the second at
 *      $04B4+X. Either way it asks $1170 what to do and jumps through one of
 *      four tables indexed by X.
 *
 *      Of those four only the first is ever taken in any scenario of the
 *      tour -- $1170 answers 3 every time. The other three and the branch
 *      at $112C are translated from the code alone. ---- */
static void dispatch_1109(unsigned t, const uint16_t tables[3]) {
    Spc *spc = spc_cpu();
    static const uint8_t wanted[3] = { 0x03, 0x02, 0x01 };
    uint16_t table = 0x1702;                       /* where it goes otherwise */
    for (int i = 0; i < 3; i++) {
        cmp_a(wanted[i]);                                   t += 2;
        if (spc->z) { table = tables[i]; t += 4; break; }   /* BEQ taken */
        t += 2;
    }
    uint16_t at = (uint16_t)(table + spc->x);       /* JMP [!a+X] */
    uint16_t target = (uint16_t)(spc_read8(at)
                                 | (spc_read8((uint16_t)(at + 1)) << 8));
    spc_at(t + 6);
    spc_jump(target);
}

static void spc_1109(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_write8(0x04D6, spc->a);                             t += 5;
    spc->a = spc->y;                 set_nz(spc->a);        t += 2;
    spc_write8(0x04D7, spc->a);                             t += 5;
    spc->a = spc_read8(dp(0x20));    set_nz(spc->a);        t += 3;
    spc_write8(0x04DF, spc->a);                             t += 5;
    spc->a = spc_read8(dp(0x21));    set_nz(spc->a);        t += 3;
    spc_write8(0x04D5, spc->a);                             t += 5;
    spc->a = spc->x;                 set_nz(spc->a);        t += 2;
    spc_write8(dp(0x2E), spc->a);                           t += 4;
    spc->c = (spc->a & 0x80) != 0;                          /* ASL A */
    spc->a = (uint8_t)(spc->a << 1); set_nz(spc->a);        t += 2;
    spc_write8(dp(0x2F), spc->a);                           t += 4;
    spc->a = spc_read8((uint16_t)(0x04B0 + spc->x));
    set_nz(spc->a);                                         t += 5;
    spc_write8(dp(0x20), spc->a);                           t += 4;
    spc_write8(dp(0x2D), spc->a);                           t += 4;

    bool straight = spc->a == 0;                            /* BEQ $1140 */
    if (straight) {
        t += 4;
    } else {
        t += 2;
        cmp_a(spc_read8((uint16_t)(0x04D0 + spc->x)));       t += 5;
        if (spc->c) {                                       /* BCS $1140 */
            straight = true;
            t += 4;
        } else {
            t += 2;
            spc_at(t + 6);  spc_call(0x1170);               t += 8;
            static const uint16_t first[3] = { 0x149A, 0x168E, 0x16CA };
            dispatch_1109(t, first);
            return;
        }
    }

    /* $1140: the second byte of the pair */
    spc->a = spc_read8((uint16_t)(0x04B4 + spc->x));
    set_nz(spc->a);                                         t += 5;
    spc_write8(dp(0x20), spc->a);                           t += 4;
    if (spc->a == 0) { spc_finish(t + 4 + 5); return; }     /* BEQ $1182 */
    t += 2;
    cmp_a(spc_read8((uint16_t)(0x04D0 + spc->x)));           t += 5;
    if (spc->c) { spc_finish(t + 4 + 5); return; }          /* BCS $1182 */
    t += 2;
    spc_at(t + 6);  spc_call(0x1170);                       t += 8;
    static const uint16_t second[3] = { 0x1594, 0x16AC, 0x16E6 };
    dispatch_1109(t, second);
}

/* The three entry points: seven stores and constants each, 26 cycles, and
 * then on into $1109 -- the two that have a branch there always take it,
 * because the Y they just loaded is never zero and a store leaves the
 * flags alone. */
static void enter_1109(uint8_t at2A, uint8_t x, uint8_t a, uint8_t y,
                       uint8_t at20, uint8_t at21) {
    Spc *spc = spc_cpu();
    spc_write8(dp(0x2A), at2A);
    spc_write8(dp(0x2B), 0x04);
    spc->x = x;  set_nz(x);
    spc->a = a;  set_nz(a);
    spc->y = y;  set_nz(y);
    spc_write8(dp(0x20), at20);
    spc_write8(dp(0x21), at21);
}

static void spc_10CF(void) {
    enter_1109(0x68, 0x01, 0xDF, 0x20, 0x0A, 0x50);
    spc_at(30);                                   /* 26 and the branch */
    spc_jump(0x1109);
}

static void spc_10E3(void) {
    enter_1109(0x70, 0x02, 0xBF, 0x40, 0x0C, 0x60);
    spc_at(30);
    spc_jump(0x1109);
}

static void spc_10F7(void) {
    enter_1109(0x78, 0x03, 0x7F, 0x80, 0x0E, 0x70);
    spc_at(26);                                   /* this one walks in */
    spc_jump(0x1109);
}

/* ---- $0C44: hand the voice's pitch at $0330+X to the loop at $0C53,
 *      which is translated as a routine of its own, but only when $47 AND
 *      $5E says the voice is due. 15 cycles when it is not, 25 to the
 *      walk-in when it is. ---- */
static void spc_0C44(void) {
    Spc *spc = spc_cpu();
    spc->a = spc_read8(dp(0x47));    set_nz(spc->a);
    spc->a &= spc_read8(dp(0x5E));   set_nz(spc->a);
    if (spc->a == 0) {                                      /* BEQ $0C90 */
        spc_finish(3 + 3 + 4 + 5);
        return;
    }
    spc->a = spc_read8((uint16_t)(0x0331 + spc->x)); set_nz(spc->a);
    spc->y = spc->a;                 set_nz(spc->y);
    spc->a = spc_read8((uint16_t)(0x0330 + spc->x)); set_nz(spc->a);
    spc_read8(dp(0x10));                                    /* MOVW $10,YA */
    spc_write8(dp(0x10), spc->a);
    spc_write8(dp(0x11), spc->y);
    spc_at(25);
    spc_jump(0x0C53);
}

/* ---- $0BFE: step two of the voice's counters down and, when either runs
 *      out, hand it to $0C91; then set every bit of A and let $0E1F scale
 *      the voice, and walk into $0C44.
 *      In every scenario of the tour both counters are already at zero and
 *      the byte at $C1+X with them, so the chip goes straight through:
 *      4 + 4 + 4 + 4 + 2 + 8 + 4 + 4 = 34 cycles to the walk-in. The three
 *      sides that do the work are translated from the code alone. ---- */
static void spc_0BFE(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = spc_read8(dp((uint8_t)(0x90 + spc->x)));  set_nz(spc->a);
                                                            t += 4;
    if (spc->a == 0) {
        t += 4;                                             /* BEQ $0C0B */
    } else {
        t += 2;
        spc->a = 0x00;  set_nz(0x00);                       t += 2;
        spc->y = 0x03;  set_nz(0x03);                       t += 2;
        {   uint16_t at = dp((uint8_t)(0x90 + spc->x));      /* DEC $90+X */
            uint8_t v = (uint8_t)(spc_read8(at) - 1);
            spc_write8(at, v);  set_nz(v);         }        t += 5;
        spc_at(t + 6);  spc_call(0x0C91);                   t += 8;
    }

    spc->y = spc_read8(dp((uint8_t)(0xC1 + spc->x)));  set_nz(spc->y);
                                                            t += 4;
    if (spc->y == 0) {
        t += 4;                                             /* BEQ $0C32 */
    } else {
        t += 2;
        spc->a = spc_read8((uint16_t)(0x02E0 + spc->x));
        set_nz(spc->a);                                     t += 5;
        if (!cbne(dp((uint8_t)(0xC0 + spc->x)))) {          /* CBNE, no flags */
            t += 6;
            {   uint16_t at = dp(0x5E);                      /* OR $5E,$47 */
                uint8_t v = (uint8_t)(spc_read8(at) | spc_read8(dp(0x47)));
                spc_write8(at, v);  set_nz(v);     }        t += 6;
            spc->a = spc_read8((uint16_t)(0x02D0 + spc->x));
            set_nz(spc->a);                                 t += 5;
            bool carry_on = spc->n == false;                /* BPL $0C24 */
            if (!carry_on) {
                t += 2;
                spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);   t += 2;
                if (spc->y != 0) { carry_on = true; t += 4; }      /* BNE $0C24 */
                else {
                    t += 2;
                    spc->a = 0x80;  set_nz(0x80);           t += 2;
                    t += 4;                                 /* BRA $0C28 */
                }
            } else {
                t += 4;
            }
            if (carry_on) {                                 /* $0C24 */
                spc->c = false;                             t += 2;
                adc_a(spc_read8((uint16_t)(0x02D1 + spc->x)));     t += 5;
            }
            spc_write8((uint16_t)(0x02D0 + spc->x), spc->a);        t += 6;
            spc_at(t + 6);  spc_call(0x0E14);               t += 8;
            t += 4;                                         /* BRA $0C37 */
            goto after;
        }
        t += 8;                                             /* CBNE taken */
        {   uint16_t at = dp((uint8_t)(0xC0 + spc->x));      /* INC $C0+X */
            uint8_t v = (uint8_t)(spc_read8(at) + 1);
            spc_write8(at, v);  set_nz(v);         }        t += 5;
    }

    spc->a = 0xFF;  set_nz(0xFF);                           t += 2;
    spc_at(t + 6);  spc_call(0x0E1F);                       t += 8;

after:
    spc->a = spc_read8(dp((uint8_t)(0x91 + spc->x)));  set_nz(spc->a);
                                                            t += 4;
    if (spc->a == 0) {
        t += 4;                                             /* BEQ $0C44 */
    } else {
        t += 2;
        spc->a = 0x30;  set_nz(0x30);                       t += 2;
        spc->y = 0x03;  set_nz(0x03);                       t += 2;
        {   uint16_t at = dp((uint8_t)(0x91 + spc->x));      /* DEC $91+X */
            uint8_t v = (uint8_t)(spc_read8(at) - 1);
            spc_write8(at, v);  set_nz(v);         }        t += 5;
        spc_at(t + 6);  spc_call(0x0C91);                   t += 8;
    }
    spc_at(t);
    spc_jump(0x0C44);
}

/* ---- $118F: step a voice's step counter at $04B8+X and see what it has
 *      come up against -- the two marks at $04BC+X and $04C0+X, and the
 *      flags at $049C+X. At one it starts the next note through $1311; at
 *      its own mark it wraps to zero; past the other it sets a bit in $46.
 *      Either way it leaves the counter in A.
 *      Three of its branches are never taken in any scenario of the tour
 *      and one side of the wrap and the call to $106C are never reached;
 *      those are translated from the code alone. ---- */
static void spc_118F(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->x = spc_read8(dp(0x2E));  set_nz(spc->x);           t += 3;
    spc->a = spc_read8((uint16_t)(0x04B8 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc->a = (uint8_t)(spc->a + 1);  set_nz(spc->a);         t += 2;
    spc_write8((uint16_t)(0x04B8 + spc->x), spc->a);         t += 6;

    bool fresh = cmp_a(0x01) == 0;                           t += 2;
    if (fresh) {                                 /* BEQ $11C7: a new note */
        t += 4;
        spc->a = spc_read8((uint16_t)(0x049C + spc->x));
        set_nz(spc->a);                                      t += 5;
        spc->a &= 0x02;  set_nz(spc->a);                     t += 2;
        if (spc->a != 0) { t += 4; goto tail; }              /* BNE $11C3 */
        t += 2;
        spc->a = spc_read8((uint16_t)(0x0450 + spc->x));
        set_nz(spc->a);                                      t += 5;
        if (spc->a != 0) { t += 4; goto second; }             /* BNE $11ED */
        t += 2;
        spc->a = (uint8_t)(spc->a + 1);  set_nz(spc->a);     t += 2;
        spc_write8((uint16_t)(0x0450 + spc->x), spc->a);     t += 6;
        spc_at(t + 6);  spc_call(0x1311);                    t += 8;
        spc->x = spc_read8(dp(0x2E));  set_nz(spc->x);       t += 3;
        spc->a = spc_read8((uint16_t)(0x0454 + spc->x));
        set_nz(spc->a);                                      t += 5;
        if (spc->a == 0) { t += 4; goto second; }            /* BEQ $11ED */
        t += 2;
        spc->x = spc_read8(dp(0x2F));  set_nz(spc->x);       t += 3;
        spc->a = spc_read8((uint16_t)(0x0459 + spc->x));
        set_nz(spc->a);                                      t += 5;
        spc->y = spc->a;  set_nz(spc->y);                    t += 2;
        spc->a = spc_read8((uint16_t)(0x0458 + spc->x));
        set_nz(spc->a);                                      t += 5;
        spc_at(t + 6);  spc_call(0x106C);                    t += 8;
    second:
        spc->x = spc_read8(dp(0x2E));  set_nz(spc->x);       t += 3;
        spc->a = spc_read8((uint16_t)(0x04C8 + spc->x));
        set_nz(spc->a);                                      t += 5;
        if (spc->a != 0) { t += 4; goto tail; }              /* BNE $11C3 */
        t += 2;
        spc->a = spc_read8(dp(0x45));  set_nz(spc->a);       t += 3;
        spc->a |= spc_read8(0x04D7);   set_nz(spc->a);       t += 4;
        spc_write8(dp(0x45), spc->a);                        t += 4;
        t += 3;                                              /* JMP $11C3 */
        goto tail;
    }
    t += 2;

    bool wrap = cmp_a(spc_read8((uint16_t)(0x04BC + spc->x))) == 0;
                                                             t += 5;
    if (wrap) {
        t += 4;                                              /* BEQ $11B6 */
    } else {
        t += 2;
        if (cmp_a(spc_read8((uint16_t)(0x04C0 + spc->x))) != 0) {
            t += 5 + 4;                                      /* BNE $11C3 */
            goto tail;
        }
        t += 5 + 2;
        spc->a = spc_read8((uint16_t)(0x049C + spc->x));
        set_nz(spc->a);                                      t += 5;
        spc->a &= 0x01;  set_nz(spc->a);                     t += 2;
        if (spc->a != 0) { t += 4; goto tail; }              /* BNE $11C3 */
        t += 2;
        spc->a = spc_read8(dp(0x46));  set_nz(spc->a);       t += 3;
        spc->a |= spc_read8(0x04D7);   set_nz(spc->a);       t += 4;
        spc_write8(dp(0x46), spc->a);                        t += 4;
        if (spc->a != 0) { t += 4; goto tail; }              /* BNE $11C3 */
        t += 2;
    }
    /* $11B6: wrap the counter */
    if (cmp_a(0xFF) != 0) {                                  /* BNE $11BE */
        t += 2 + 4;
        spc->a = 0x00;  set_nz(0x00);                        t += 2;
    } else {
        t += 2 + 2;
        spc->a = 0xFE;  set_nz(0xFE);                        t += 2;
        t += (spc->a != 0) ? 4 : 2;                          /* BNE $11C0 */
        if (spc->a == 0) { spc->a = 0x00;  set_nz(0x00);  t += 2; }
    }
    spc_write8((uint16_t)(0x04B8 + spc->x), spc->a);         t += 6;

tail:
    spc->a = spc_read8((uint16_t)(0x04B8 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc_finish(t + 5);
}

/* ---- $06DA: work out where in the note's envelope the voice is and hand
 *      the two bytes of it to the mixer. $11 doubled and divided by 24
 *      picks an entry in the table at $0E7A -- the quotient says how far
 *      to shift and the remainder which entry -- and the distance between
 *      that entry and the next is scaled by $10, shifted right six times
 *      less the quotient, and then multiplied out against the voice's own
 *      two bytes at $0220+X and $0221+X. What comes out goes to the mixer
 *      through $0747, which this routine walks into. ---- */
static void spc_06DA(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_push8(spc->x);                                       t += 4;
    spc->a = spc_read8(dp(0x11));  set_nz(spc->a);           t += 3;
    spc->c = (spc->a & 0x80) != 0;                           /* ASL A */
    spc->a = (uint8_t)(spc->a << 1);  set_nz(spc->a);        t += 2;
    spc->y = 0x00;  set_nz(0x00);                            t += 2;
    spc->x = 0x18;  set_nz(0x18);                            t += 2;
    div_ya();                                                t += 12;
    spc->x = spc->a;  set_nz(spc->x);                        t += 2;
    spc->a = spc_read8((uint16_t)(0x0E7B + spc->y));
    set_nz(spc->a);                                          t += 5;
    spc_write8(dp(0x15), spc->a);                            t += 4;
    spc->a = spc_read8((uint16_t)(0x0E7A + spc->y));
    set_nz(spc->a);                                          t += 5;
    spc_write8(dp(0x14), spc->a);                            t += 4;
    spc->a = spc_read8((uint16_t)(0x0E7D + spc->y));
    set_nz(spc->a);                                          t += 5;
    spc_push8(spc->a);                                       t += 4;
    spc->a = spc_read8((uint16_t)(0x0E7C + spc->y));
    set_nz(spc->a);                                          t += 5;
    spc->y = spc_pop8();                                     t += 4;
    subw_ya(read_dp16(0x14));                                t += 5;
    spc->y = spc_read8(dp(0x10));  set_nz(spc->y);           t += 3;
    mul_ya();                                                t += 9;
    spc->a = spc->y;  set_nz(spc->a);                        t += 2;
    spc->y = 0x00;  set_nz(0x00);                            t += 2;
    addw_ya(read_dp16(0x14));                                t += 5;
    spc_write8(dp(0x15), spc->y);                            t += 4;
    spc->c = (spc->a & 0x80) != 0;                           /* ASL A */
    spc->a = (uint8_t)(spc->a << 1);  set_nz(spc->a);        t += 2;
    {   uint16_t at = dp(0x15);                              /* ROL $15 */
        uint8_t v = spc_read8(at);
        bool carry = (v & 0x80) != 0;
        v = (uint8_t)((v << 1) | (spc->c ? 1 : 0));
        spc->c = carry;
        spc_write8(at, v);  set_nz(v);          }            t += 4;
    spc_write8(dp(0x14), spc->a);                            t += 4;
    t += 4;                                                  /* BRA $070D */
    for (;;) {                                               /* six shifts less
                                                              * the quotient */
        cmp_x(0x06);                                         t += 2;
        if (spc->x == 0x06) { t += 2; break; }               /* BNE $0709 */
        t += 4;
        {   uint16_t at = dp(0x15);                          /* LSR $15 */
            uint8_t v = spc_read8(at);
            spc->c = (v & 1) != 0;
            v = (uint8_t)(v >> 1);
            spc_write8(at, v);  set_nz(v);      }            t += 4;
        {   bool carry = (spc->a & 1) != 0;                  /* ROR A */
            spc->a = (uint8_t)((spc->a >> 1) | (spc->c ? 0x80 : 0));
            spc->c = carry;  set_nz(spc->a);    }            t += 2;
        spc->x = (uint8_t)(spc->x + 1);  set_nz(spc->x);     t += 2;
    }
    spc_write8(dp(0x14), spc->a);                            t += 4;
    spc->x = spc_pop8();                                     t += 4;
    spc->a = spc_read8((uint16_t)(0x0220 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc->y = spc_read8(dp(0x15));  set_nz(spc->y);           t += 3;
    mul_ya();                                                t += 9;
    spc_read8(dp(0x16));                                     /* MOVW $16,YA */
    spc_write8(dp(0x16), spc->a);
    spc_write8(dp(0x17), spc->y);                            t += 5;
    spc->a = spc_read8((uint16_t)(0x0220 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc->y = spc_read8(dp(0x14));  set_nz(spc->y);           t += 3;
    mul_ya();                                                t += 9;
    spc_push8(spc->y);                                       t += 4;
    spc->a = spc_read8((uint16_t)(0x0221 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc->y = spc_read8(dp(0x14));  set_nz(spc->y);           t += 3;
    mul_ya();                                                t += 9;
    addw_ya(read_dp16(0x16));                                t += 5;
    spc_read8(dp(0x16));
    spc_write8(dp(0x16), spc->a);
    spc_write8(dp(0x17), spc->y);                            t += 5;
    spc->a = spc_read8((uint16_t)(0x0221 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc->y = spc_read8(dp(0x15));  set_nz(spc->y);           t += 3;
    mul_ya();                                                t += 9;
    spc->y = spc->a;  set_nz(spc->y);                        t += 2;
    spc->a = spc_pop8();                                     t += 4;
    addw_ya(read_dp16(0x16));                                t += 5;
    spc_read8(dp(0x16));
    spc_write8(dp(0x16), spc->a);
    spc_write8(dp(0x17), spc->y);                            t += 5;
    spc->a = spc->x;  set_nz(spc->a);                        t += 2;
    spc->a = (uint8_t)((spc->a >> 4) | (spc->a << 4));       /* XCN */
    set_nz(spc->a);                                          t += 5;
    spc->c = (spc->a & 1) != 0;  spc->a >>= 1;               /* LSR A */
    set_nz(spc->a);                                          t += 2;
    spc->a |= 0x02;  set_nz(spc->a);                         t += 2;
    spc->y = spc->a;  set_nz(spc->y);                        t += 2;
    spc->a = spc_read8(dp(0x16));  set_nz(spc->a);           t += 3;
    spc_at(t + 6);  spc_call(0x0747);                        t += 8;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc->a = spc_read8(dp(0x17));  set_nz(spc->a);           t += 3;
    spc_at(t);
    spc_jump(0x0747);                            /* and into it a second time */
}

/* ---- $1311: start a note. It takes the three or four bytes the sequence
 *      has queued at [$22], hands the first to $093E to set the voice's
 *      sample, keeps the next two as the voice's own pair at $0321+X and
 *      $0351+X, sends the pitch through $0C53, and walks into $06DA with
 *      what is left. The side at $1320 that sets a bit in $49 instead of
 *      clearing one runs in no scenario of the tour. ---- */
static void spc_1311(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = spc_read8(dp(0x2A));  set_nz(spc->a);           t += 3;
    spc->a = (uint8_t)(spc->a + 1);  set_nz(spc->a);         t += 2;
    spc->a = (uint8_t)(spc->a + 1);  set_nz(spc->a);         t += 2;
    spc->y = spc_read8(dp(0x2B));  set_nz(spc->y);           t += 3;
    spc_read8(dp(0x22));                                     /* MOVW $22,YA */
    spc_write8(dp(0x22), spc->a);
    spc_write8(dp(0x23), spc->y);                            t += 5;
    spc->y = 0x00;  set_nz(0x00);                            t += 2;
    spc->a = spc_read8((uint16_t)(0x04CC + spc->x));
    set_nz(spc->a);                                          t += 5;
    bool clear = spc->a == 0;                                /* BEQ $1329 */
    if (clear) {
        t += 4;
    } else {
        t += 2;
        spc->a = spc_read8(dp(0x49));  set_nz(spc->a);       t += 3;
        spc->a |= spc_read8(0x04D7);   set_nz(spc->a);       t += 4;
        spc_write8(dp(0x49), spc->a);                        t += 4;
        if (spc->a != 0) t += 4;                             /* BNE $1330 */
        else { t += 2; clear = true; }
    }
    if (clear) {                                             /* $1329 */
        spc->a = spc_read8(dp(0x49));  set_nz(spc->a);       t += 3;
        spc->a &= spc_read8(0x04D6);   set_nz(spc->a);       t += 4;
        spc_write8(dp(0x49), spc->a);                        t += 4;
    }
    spc->a = spc_read8(dp(0x47));  set_nz(spc->a);           t += 3;
    spc->a &= spc_read8(0x04D6);   set_nz(spc->a);           t += 4;
    spc_write8(dp(0x47), spc->a);                            t += 4;
    spc->x = spc_read8(0x04DF);  set_nz(spc->x);             t += 4;
    spc->a = spc_read8((uint16_t)(0x0321 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc_write8((uint16_t)(0x04E0 + spc->x), spc->a);         t += 6;
    spc->a = spc_read8((uint16_t)(0x0351 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc_write8((uint16_t)(0x04F0 + spc->x), spc->a);         t += 6;
    spc->a = spc_read8((uint16_t)(read_dp16(0x22) + spc->y));
    set_nz(spc->a);                                          t += 6;
    spc_push8(spc->y);                                       t += 4;
    spc_at(t + 6);  spc_call(0x093E);                        t += 8;
    spc->y = spc_pop8();                                     t += 4;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc->a = spc_read8((uint16_t)(read_dp16(0x22) + spc->y));
    set_nz(spc->a);                                          t += 6;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc_write8((uint16_t)(0x0321 + spc->x), spc->a);         t += 6;
    spc->a = spc_read8((uint16_t)(read_dp16(0x22) + spc->y));
    set_nz(spc->a);                                          t += 6;
    spc->a &= 0xC0;  set_nz(spc->a);                         t += 2;
    spc_write8((uint16_t)(0x0351 + spc->x), spc->a);         t += 6;
    spc->a = spc_read8((uint16_t)(read_dp16(0x22) + spc->y));
    set_nz(spc->a);                                          t += 6;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc->a &= 0x3F;  set_nz(spc->a);                         t += 2;
    spc_write8(dp(0x11), spc->a);                            t += 4;
    spc_write8(dp(0x10), 0x00);                              t += 5;
    spc_push8(spc->y);                                       t += 4;
    spc_at(t + 6);  spc_call(0x0C53);                        t += 8;
    spc->y = spc_pop8();                                     t += 4;
    spc->a = spc_read8((uint16_t)(read_dp16(0x22) + spc->y));
    set_nz(spc->a);                                          t += 6;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc_write8(dp(0x11), spc->a);                            t += 4;
    spc->a = spc_read8((uint16_t)(read_dp16(0x22) + spc->y));
    set_nz(spc->a);                                          t += 6;
    spc_write8(dp(0x10), spc->a);                            t += 4;
    spc_at(t + 3);
    spc_jump(0x06DA);
}

/* ---- $06C4: the step the envelope moves this tick, which three routines
 *      come here for. $11 says where in the note we are: past $34 it takes
 *      the step as it stands, between $13 and $34 it doubles it and counts
 *      a borrow into Y, and before $13 it leaves the word at $10 alone and
 *      goes straight on. 23, 22 or 34 cycles of its own. ---- */
static void spc_06C4(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->y = 0x00;  set_nz(0x00);                            t += 2;
    spc->a = spc_read8(dp(0x11));  set_nz(spc->a);           t += 3;
    spc->c = true;                                           t += 2;
    sbc_a(0x34);                                             t += 2;
    if (!spc->c) {                                           /* BCS $06D6 */
        t += 2;
        spc->a = spc_read8(dp(0x11));  set_nz(spc->a);       t += 3;
        spc->c = true;                                       t += 2;
        sbc_a(0x13);                                         t += 2;
        if (spc->c) {                                        /* BCS $06DA */
            spc_at(t + 4);
            spc_jump(0x06DA);
            return;
        }
        t += 2;
        spc->y = (uint8_t)(spc->y - 1);  set_nz(spc->y);     t += 2;
        spc->c = (spc->a & 0x80) != 0;                       /* ASL A */
        spc->a = (uint8_t)(spc->a << 1);  set_nz(spc->a);    t += 2;
    } else {
        t += 4;
    }
    addw_ya(read_dp16(0x10));                                t += 5;
    spc_read8(dp(0x10));                                     /* MOVW $10,YA */
    spc_write8(dp(0x10), spc->a);
    spc_write8(dp(0x11), spc->y);                            t += 5;
    spc_at(t);
    spc_jump(0x06DA);
}

/* ---- $065A: start a note on a voice. Y carries the note; below $C8 it is
 *      turned into a pitch against $50 and $02F0+X and kept at $0360+X, the
 *      voice's counters and flags are cleared, and $0B7A is asked to set it
 *      going. Above $CA the note is handed to $093B first and comes back as
 *      $A4; between $C8 and $CA, or when $1A AND $47 says the voice is
 *      spoken for, the routine returns without doing anything.
 *      It walks out through $06C4 into $06DA, so the note's envelope is set
 *      in the same breath. The two sides at $065E and $066B are never taken
 *      in any scenario of the tour. ---- */
static void spc_065A(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    cmp_y(0xCA);                                             t += 2;
    if (!spc->c) {                                           /* BCC $0663 */
        t += 4;
    } else {
        t += 2;
        spc_at(t + 6);  spc_call(0x093B);                    t += 8;
        spc->y = 0xA4;  set_nz(0xA4);                        t += 2;
    }
    cmp_y(0xC8);                                             t += 2;
    if (spc->c) { spc_finish(t + 4 + 5); return; }           /* BCS $0659 */
    t += 2;
    spc->a = spc_read8(dp(0x1A));   set_nz(spc->a);          t += 3;
    spc->a &= spc_read8(dp(0x47));  set_nz(spc->a);          t += 3;
    if (spc->a != 0) { spc_finish(t + 4 + 5); return; }      /* BNE $0659 */
    t += 2;
    spc->a = spc->y;  set_nz(spc->a);                        t += 2;
    spc->a &= 0x7F;   set_nz(spc->a);                        t += 2;
    spc->c = false;                                          t += 2;
    adc_a(spc_read8(dp(0x50)));                              t += 3;
    spc->c = false;                                          t += 2;
    adc_a(spc_read8((uint16_t)(0x02F0 + spc->x)));           t += 5;
    spc_write8((uint16_t)(0x0361 + spc->x), spc->a);         t += 6;
    spc->a = spc_read8((uint16_t)(0x0381 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc_write8((uint16_t)(0x0360 + spc->x), spc->a);         t += 6;
    spc->a = spc_read8((uint16_t)(0x02B1 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc->c = (spc->a & 1) != 0;  spc->a >>= 1;               /* LSR A */
    set_nz(spc->a);                                          t += 2;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    {   bool carry = (spc->a & 1) != 0;                      /* ROR A: the bit
                                                              * LSR kept */
        spc->a = (uint8_t)((spc->a >> 1) | (spc->c ? 0x80 : 0));
        spc->c = carry;  set_nz(spc->a);        }            t += 2;
    spc_write8((uint16_t)(0x02A0 + spc->x), spc->a);         t += 6;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    spc_write8(dp((uint8_t)(0xB0 + spc->x)), spc->a);        t += 5;
    spc_write8((uint16_t)(0x0100 + spc->x), spc->a);         t += 6;
    spc_write8((uint16_t)(0x02D0 + spc->x), spc->a);         t += 6;
    spc_write8(dp((uint8_t)(0xC0 + spc->x)), spc->a);        t += 5;
    {   uint16_t at = dp(0x5E);                              /* OR $5E,$47 */
        uint8_t v = (uint8_t)(spc_read8(at) | spc_read8(dp(0x47)));
        spc_write8(at, v);  set_nz(v);          }            t += 6;
    {   uint16_t at = dp(0x45);                              /* OR $45,$47 */
        uint8_t v = (uint8_t)(spc_read8(at) | spc_read8(dp(0x47)));
        spc_write8(at, v);  set_nz(v);          }            t += 6;
    spc->a = spc_read8((uint16_t)(0x0280 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc_write8(dp((uint8_t)(0xA0 + spc->x)), spc->a);        t += 5;
    if (spc->a != 0) {                                       /* BEQ $06C1 */
        t += 2;
        spc->a = spc_read8((uint16_t)(0x0281 + spc->x));
        set_nz(spc->a);                                      t += 5;
        spc_write8(dp((uint8_t)(0xA1 + spc->x)), spc->a);    t += 5;
        spc->a = spc_read8((uint16_t)(0x0290 + spc->x));
        set_nz(spc->a);                                      t += 5;
        if (spc->a == 0) {                                   /* BNE $06B7 */
            t += 2;
            spc->a = spc_read8((uint16_t)(0x0361 + spc->x));
            set_nz(spc->a);                                  t += 5;
            spc->c = true;                                   t += 2;
            sbc_a(spc_read8((uint16_t)(0x0291 + spc->x)));   t += 5;
            spc_write8((uint16_t)(0x0361 + spc->x), spc->a); t += 6;
        } else {
            t += 4;
        }
        spc->a = spc_read8((uint16_t)(0x0291 + spc->x));
        set_nz(spc->a);                                      t += 5;
        spc->c = false;                                      t += 2;
        adc_a(spc_read8((uint16_t)(0x0361 + spc->x)));       t += 5;
        spc_at(t + 6);  spc_call(0x0B62);                    t += 8;
    } else {
        t += 4;
    }
    spc_at(t + 6);  spc_call(0x0B7A);                        t += 8;
    spc_at(t);
    spc_jump(0x06C4);
}

/* ---- $0D6A: scale the envelope step by the voice's own byte at $B1+X and
 *      hand it to $0DFF, then on to $06C4. A is doubled twice and flipped
 *      when that carried, which is how the sign survives the multiply. The
 *      side at $0D7E, for a byte of $F1 or more, is never taken here. ---- */
static void spc_0D6A(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_write8(dp(0x12), spc->a);                            t += 4;
    for (int i = 0; i < 2; i++) {                            /* ASL A twice */
        spc->c = (spc->a & 0x80) != 0;
        spc->a = (uint8_t)(spc->a << 1);  set_nz(spc->a);    t += 2;
    }
    if (spc->c) {                                            /* BCC $0D72 */
        t += 2;
        spc->a ^= 0xFF;  set_nz(spc->a);                     t += 2;
    } else {
        t += 4;
    }
    spc->y = spc->a;  set_nz(spc->y);                        t += 2;
    spc->a = spc_read8(dp((uint8_t)(0xB1 + spc->x)));
    set_nz(spc->a);                                          t += 4;
    cmp_a(0xF1);                                             t += 2;
    if (spc->c) {                                            /* BCC $0D7E */
        t += 2;
        spc->a &= 0x0F;  set_nz(spc->a);                     t += 2;
        mul_ya();                                            t += 9;
        t += 4;                                              /* BRA $0D82 */
    } else {
        t += 4;
        mul_ya();                                            t += 9;
        spc->a = spc->y;  set_nz(spc->a);                    t += 2;
        spc->y = 0x00;    set_nz(0x00);                      t += 2;
    }
    spc_at(t + 6);  spc_call(0x0DFF);                        t += 8;
    spc_at(t + 3);                                           /* JMP $06C4 */
    spc_jump(0x06C4);
}

/* ---- $0D8A: the way out. When $0DE9 has set bit 7 of $13 the envelope
 *      still has a step to take, so it goes on to $06C4; otherwise the
 *      routine is done. 10 cycles either way. ---- */
static void spc_0D8A(void) {
    Spc *spc = spc_cpu();
    if ((spc_read8(dp(0x13)) & 0x80) != 0) {                 /* BBS 7 taken */
        spc_at(10);
        spc_jump(0x06C4);
        return;
    }
    spc_finish(10);
}

/* ---- $0D8E: carry a voice one tick further. It clears the mark at $13,
 *      takes the voice's pitch from $0330+X, lets $0B7A move it, and when
 *      the voice has gone quiet hands $0370+X to $0DE9 to fade it. Then, if
 *      the byte at $B1+X differs from the one at $02B0+X, the envelope step
 *      at $02A0+X is scaled by $51 and the routine walks into $0D6A with
 *      it; if not, it leaves through $0D8A.
 *      Five sides of this never run in any scenario of the tour: the two
 *      that call $0E07 and $0DE9 up front, the call to $0C53 after the mark
 *      at $13 has been set, and the pair at $0DAA. ---- */
static void spc_0D8E(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    {   uint16_t at = dp(0x13);                              /* CLR1 $13.7 */
        spc_write8(at, (uint8_t)(spc_read8(at) & 0x7F));  }  t += 4;
    spc->a = spc_read8(dp((uint8_t)(0xC1 + spc->x)));
    set_nz(spc->a);                                          t += 4;
    if (spc->a != 0) {                                       /* BEQ $0D9D */
        t += 2;
        spc->a = spc_read8((uint16_t)(0x02E0 + spc->x));
        set_nz(spc->a);                                      t += 5;
        if (!cbne(dp((uint8_t)(0xC0 + spc->x)))) {
            t += 6;
            spc_at(t + 6);  spc_call(0x0E07);                t += 8;
        } else {
            t += 8;
        }
    } else {
        t += 4;
    }
    spc->a = spc_read8((uint16_t)(0x0331 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc->y = spc->a;  set_nz(spc->y);                        t += 2;
    spc->a = spc_read8((uint16_t)(0x0330 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc_read8(dp(0x10));                                     /* MOVW $10,YA */
    spc_write8(dp(0x10), spc->a);
    spc_write8(dp(0x11), spc->y);                            t += 5;
    spc->a = spc_read8(dp((uint8_t)(0x91 + spc->x)));
    set_nz(spc->a);                                          t += 4;
    if (spc->a != 0) {                                       /* BEQ $0DB4 */
        t += 2;
        spc->a = spc_read8((uint16_t)(0x0341 + spc->x));
        set_nz(spc->a);                                      t += 5;
        spc->y = spc->a;  set_nz(spc->y);                    t += 2;
        spc->a = spc_read8((uint16_t)(0x0340 + spc->x));
        set_nz(spc->a);                                      t += 5;
        spc_at(t + 6);  spc_call(0x0DE9);                    t += 8;
    } else {
        t += 4;
    }
    if ((spc_read8(dp(0x13)) & 0x80) != 0) {                 /* BBC 7 not taken */
        t += 5;
        spc_at(t + 6);  spc_call(0x0C53);                    t += 8;
    } else {
        t += 7;
    }
    {   uint16_t at = dp(0x13);                              /* CLR1 $13.7 */
        spc_write8(at, (uint8_t)(spc_read8(at) & 0x7F));  }  t += 4;
    spc_at(t + 6);  spc_call(0x0B7A);                        t += 8;
    spc->a = spc_read8(dp((uint8_t)(0xA0 + spc->x)));
    set_nz(spc->a);                                          t += 4;
    if (spc->a != 0) {                                       /* BEQ $0DD1 */
        t += 2;
        spc->a = spc_read8(dp((uint8_t)(0xA1 + spc->x)));
        set_nz(spc->a);                                      t += 4;
        if (spc->a == 0) {                                   /* BNE $0DD1 */
            t += 2;
            spc->a = spc_read8((uint16_t)(0x0371 + spc->x));
            set_nz(spc->a);                                  t += 5;
            spc->y = spc->a;  set_nz(spc->y);                t += 2;
            spc->a = spc_read8((uint16_t)(0x0370 + spc->x));
            set_nz(spc->a);                                  t += 5;
            spc_at(t + 6);  spc_call(0x0DE9);                t += 8;
        } else {
            t += 4;
        }
    } else {
        t += 4;
    }
    spc->a = spc_read8(dp((uint8_t)(0xB1 + spc->x)));
    set_nz(spc->a);                                          t += 4;
    if (spc->a == 0) {                                       /* BEQ $0D8A */
        spc_at(t + 4);
        spc_jump(0x0D8A);
        return;
    }
    t += 2;
    spc->a = spc_read8((uint16_t)(0x02B0 + spc->x));
    set_nz(spc->a);                                          t += 5;
    if (cbne(dp((uint8_t)(0xB0 + spc->x)))) {                /* CBNE $0D8A */
        spc_at(t + 8);
        spc_jump(0x0D8A);
        return;
    }
    t += 6;
    spc->y = spc_read8(dp(0x51));  set_nz(spc->y);           t += 3;
    spc->a = spc_read8((uint16_t)(0x02A1 + spc->x));
    set_nz(spc->a);                                          t += 5;
    mul_ya();                                                t += 9;
    spc->a = spc->y;  set_nz(spc->a);                        t += 2;
    spc->c = false;                                          t += 2;
    adc_a(spc_read8((uint16_t)(0x02A0 + spc->x)));           t += 5;
    spc_at(t + 3);                                           /* JMP $0D6A */
    spc_jump(0x0D6A);
}

/* ---- $0D88: one step further along the voice's own counter, and then out
 *      through $0D8A. ---- */
static void spc_0D88(void) {
    Spc *spc = spc_cpu();
    uint16_t at = dp((uint8_t)(0xB0 + spc->x));
    spc_write8(at, (uint8_t)(spc_read8(at) + 1));
    spc_at(5);
    spc_jump(0x0D8A);
}

/* ---- $0CB5: read the sequence. This is the part of the driver that walks
 *      through the bytes a voice has queued at [$14] and acts on them, and
 *      it is the only routine here with a loop that re-enters itself at
 *      three different places, so it is written with the labels the chip
 *      uses rather than folded into nested ifs.
 *
 *      A byte with its top bit clear is a note length and is stepped over;
 *      a byte with it set is a command. $C8 ends the voice, $EF takes the
 *      next two bytes as a new place to read from, anything from $E0 up
 *      skips as many bytes as the table at $0AFF says, and anything below
 *      $E0 hands $47 to $0747 and stops. A zero byte is the end of the
 *      sequence, which sends it back to the start at $0230+X or $0240+X
 *      depending on $17.
 *
 *      After that it moves the voice on: $A0+X and $A1+X count down, $0B7A
 *      moves the pitch, and if $B1+X differs from $02B0+X the envelope
 *      steps and the routine walks into $0D6A. The side at $0D51 -- the
 *      only place in this driver that touches the second direct page, with
 *      SETP and CLRP around it -- runs in no scenario of the tour. ---- */
static void spc_0CB5(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = spc_read8(dp((uint8_t)(0x71 + spc->x)));  set_nz(spc->a);
                                                             t += 4;
    if (spc->a == 0) { t += 4; goto done; }                  /* BEQ $0D1E */
    t += 2;
    {   uint16_t at = dp((uint8_t)(0x71 + spc->x));           /* DEC $71+X */
        uint8_t v = (uint8_t)(spc_read8(at) - 1);
        spc_write8(at, v);  set_nz(v);          }            t += 5;
    if (!spc->z) {                                           /* BEQ $0CC2 */
        t += 2;
        spc->a = 0x02;  set_nz(0x02);                        t += 2;
        if (cbne(dp((uint8_t)(0x70 + spc->x)))) { t += 8; goto done; }
        t += 6;
    } else {
        t += 4;
    }

    /* $0CC2 */
    spc->a = spc_read8(dp((uint8_t)(0x80 + spc->x)));  set_nz(spc->a);
                                                             t += 4;
    spc_write8(dp(0x17), spc->a);                            t += 4;
    spc->a = spc_read8(dp((uint8_t)(0x30 + spc->x)));  set_nz(spc->a);
                                                             t += 4;
    spc->y = spc_read8(dp((uint8_t)(0x31 + spc->x)));  set_nz(spc->y);
                                                             t += 4;

pointer:                                                     /* $0CCA */
    spc_read8(dp(0x14));                                     /* MOVW $14,YA */
    spc_write8(dp(0x14), spc->a);
    spc_write8(dp(0x15), spc->y);                            t += 5;
    spc->y = 0x00;  set_nz(0x00);                            t += 2;

next:                                                        /* $0CCE */
    spc->a = spc_read8((uint16_t)(read_dp16(0x14) + spc->y));
    set_nz(spc->a);                                          t += 6;
    if (spc->z) {                                            /* BEQ $0CF0 */
        t += 4;
        spc->a = spc_read8(dp(0x17));  set_nz(spc->a);       t += 3;
        if (spc->z) { t += 4; goto finish; }                 /* BEQ $0D17 */
        t += 2;
        {   uint16_t at = dp(0x17);                          /* DEC $17 */
            uint8_t v = (uint8_t)(spc_read8(at) - 1);
            spc_write8(at, v);  set_nz(v);      }            t += 4;
        uint16_t from = spc->z ? 0x0230 : 0x0240;            /* BNE $0D02 */
        t += spc->z ? 2 : 4;
        spc->a = spc_read8((uint16_t)(from + 1 + spc->x));
        set_nz(spc->a);                                      t += 5;
        spc_push8(spc->a);                                   t += 4;
        spc->a = spc_read8((uint16_t)(from + spc->x));
        set_nz(spc->a);                                      t += 5;
        spc->y = spc_pop8();                                 t += 4;
        t += 4;                                              /* BRA $0CCA */
        goto pointer;
    }
    t += 2;
    if (!spc->n) {                                           /* BMI $0CDB */
        t += 2;
        for (;;) {                                           /* $0CD4: step
                                                              * over lengths */
            spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y); t += 2;
            if (spc->n) { t += 4; goto finish; }             /* BMI $0D17 */
            t += 2;
            spc->a = spc_read8((uint16_t)(read_dp16(0x14) + spc->y));
            set_nz(spc->a);                                  t += 6;
            if (!spc->n) { t += 4; continue; }               /* BPL $0CD4 */
            t += 2;
            break;
        }
    } else {
        t += 4;
    }

    /* $0CDB: a command */
    if (cmp_a(0xC8) == 0) { t += 2 + 4; goto done; }          /* BEQ $0D1E */
    t += 2 + 2;
    if (cmp_a(0xEF) == 0) {                                   /* BEQ $0D0C */
        t += 2 + 4;
        spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);     t += 2;
        spc->a = spc_read8((uint16_t)(read_dp16(0x14) + spc->y));
        set_nz(spc->a);                                      t += 6;
        spc_push8(spc->a);                                   t += 4;
        spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);     t += 2;
        spc->a = spc_read8((uint16_t)(read_dp16(0x14) + spc->y));
        set_nz(spc->a);                                      t += 6;
        spc->y = spc->a;  set_nz(spc->y);                    t += 2;
        spc->a = spc_pop8();                                 t += 4;
        t += 4;                                              /* BRA $0CCA */
        goto pointer;
    }
    t += 2 + 2;
    cmp_a(0xE0);                                             t += 2;
    if (!spc->c) { t += 4; goto finish; }                    /* BCC $0D17 */
    t += 2;
    spc_push8(spc->y);                                       t += 4;
    spc->y = spc->a;  set_nz(spc->y);                        t += 2;
    spc->a = spc_pop8();                                     t += 4;
    adc_a(spc_read8((uint16_t)(0x0AFF + spc->y)));           t += 5;
    spc->y = spc->a;  set_nz(spc->y);                        t += 2;
    t += 4;                                                  /* BRA $0CCE */
    goto next;

finish:                                                      /* $0D17 */
    spc->a = spc_read8(dp(0x47));  set_nz(spc->a);           t += 3;
    spc->y = 0x5C;  set_nz(0x5C);                            t += 2;
    spc_at(t + 6);  spc_call(0x0747);                        t += 8;

done:                                                        /* $0D1E */
    {   uint16_t at = dp(0x13);                              /* CLR1 $13.7 */
        spc_write8(at, (uint8_t)(spc_read8(at) & 0x7F));  }  t += 4;
    spc->a = spc_read8(dp((uint8_t)(0xA0 + spc->x)));  set_nz(spc->a);
                                                             t += 4;
    if (spc->a != 0) {                                       /* BEQ $0D37 */
        t += 2;
        spc->a = spc_read8(dp((uint8_t)(0xA1 + spc->x)));  set_nz(spc->a);
                                                             t += 4;
        if (spc->a != 0) {                                   /* BEQ $0D2C */
            t += 2;
            {   uint16_t at = dp((uint8_t)(0xA1 + spc->x));   /* DEC $A1+X */
                uint8_t v = (uint8_t)(spc_read8(at) - 1);
                spc_write8(at, v);  set_nz(v);  }            t += 5;
            t += 4;                                          /* BRA $0D37 */
        } else {
            t += 4;
            {   uint16_t at = dp(0x13);                      /* SET1 $13.7 */
                spc_write8(at, (uint8_t)(spc_read8(at) | 0x80));  }  t += 4;
            spc->a = 0x60;  set_nz(0x60);                    t += 2;
            spc->y = 0x03;  set_nz(0x03);                    t += 2;
            {   uint16_t at = dp((uint8_t)(0xA0 + spc->x));   /* DEC $A0+X */
                uint8_t v = (uint8_t)(spc_read8(at) - 1);
                spc_write8(at, v);  set_nz(v);  }            t += 5;
            spc_at(t + 6);  spc_call(0x0C94);                t += 8;
        }
    } else {
        t += 4;
    }

    /* $0D37 */
    spc_at(t + 6);  spc_call(0x0B7A);                        t += 8;
    spc->a = spc_read8(dp((uint8_t)(0xB1 + spc->x)));  set_nz(spc->a);
                                                             t += 4;
    if (spc->a == 0) {                                       /* BEQ $0D8A */
        spc_at(t + 4);
        spc_jump(0x0D8A);
        return;
    }
    t += 2;
    spc->a = spc_read8((uint16_t)(0x02B0 + spc->x));  set_nz(spc->a);
                                                             t += 5;
    if (cbne(dp((uint8_t)(0xB0 + spc->x)))) {                /* CBNE $0D88 */
        spc_at(t + 8);
        spc_jump(0x0D88);
        return;
    }
    t += 6;
    spc->a = spc_read8((uint16_t)(0x0100 + spc->x));  set_nz(spc->a);
                                                             t += 5;
    if (cmp_a(spc_read8((uint16_t)(0x02B1 + spc->x))) == 0) {
        t += 5 + 2;                                          /* BNE $0D51 */
        spc->a = spc_read8((uint16_t)(0x02C1 + spc->x));  set_nz(spc->a);
                                                             t += 5;
        t += 4;                                              /* BRA $0D5E */
    } else {
        t += 5 + 4;
        spc->p = true;                                       /* SETP */
                                                             t += 2;
        {   uint16_t at = dp(spc->x);                        /* INC $00+X, now
                                                              * on the second
                                                              * direct page */
            uint8_t v = (uint8_t)(spc_read8(at) + 1);
            spc_write8(at, v);  set_nz(v);      }            t += 5;
        spc->p = false;                                      /* CLRP */
                                                             t += 2;
        spc->y = spc->a;  set_nz(spc->y);                    t += 2;
        if (spc->z) {                                        /* BEQ $0D5A */
            t += 4;
        } else {
            t += 2;
            spc->a = spc_read8(dp((uint8_t)(0xB1 + spc->x)));
            set_nz(spc->a);                                  t += 4;
        }
        spc->c = false;                                      t += 2;
        adc_a(spc_read8((uint16_t)(0x02C0 + spc->x)));       t += 5;
    }
    spc_write8(dp((uint8_t)(0xB1 + spc->x)), spc->a);        t += 5;
    spc->a = spc_read8((uint16_t)(0x02A0 + spc->x));  set_nz(spc->a);
                                                             t += 5;
    spc->c = false;                                          t += 2;
    adc_a(spc_read8((uint16_t)(0x02A1 + spc->x)));           t += 5;
    spc_write8((uint16_t)(0x02A0 + spc->x), spc->a);         t += 6;
    spc_at(t);
    spc_jump(0x0D6A);
}

/* MOVW YA,d: the word comes in whole, and the flags come off all sixteen
 * bits. */
static void movw_in(uint8_t offset) {
    Spc *spc = spc_cpu();
    movw_ya(read_dp16(offset));
}

/* MOVW d,YA: and back out again, reading the low byte first as the chip
 * does, and leaving the flags alone. */
static void movw_out(uint8_t offset) {
    Spc *spc = spc_cpu();
    spc_read8(dp(offset));
    spc_write8(dp(offset), spc->a);
    spc_write8(dp((uint8_t)(offset + 1)), spc->y);
}

/* DBNZ on a byte in memory: one off, branch while it is not zero, and no
 * flags either way. */
static bool dbnz(uint8_t offset) {
    uint16_t at = dp(offset);
    uint8_t v = (uint8_t)(spc_read8(at) - 1);
    spc_write8(at, v);
    return v != 0;
}

/* ---- $076C: take the song number in A, look its place up in the table at
 *      $26C1, and leave the mark at $0C saying there are two things to do.
 *      It walks into $077C. ---- */
static void spc_076C(void) {
    Spc *spc = spc_cpu();
    spc_write8(dp(0x04), spc->a);                            /* MOV $04,A */
    spc->c = (spc->a & 0x80) != 0;                           /* ASL A */
    spc->a = (uint8_t)(spc->a << 1);  set_nz(spc->a);
    spc->x = spc->a;  set_nz(spc->x);
    spc->a = spc_read8((uint16_t)(0x26C2 + spc->x));  set_nz(spc->a);
    spc->y = spc->a;  set_nz(spc->y);
    spc->a = spc_read8((uint16_t)(0x26C1 + spc->x));  set_nz(spc->a);
    movw_out(0x40);
    spc_write8(dp(0x0C), 0x02);
    spc_at(4 + 2 + 2 + 5 + 2 + 5 + 5 + 5);                   /* 30 */
    spc_jump(0x077C);
}

/* ---- $077C: set every voice that $1A names as busy in $46, by handing
 *      TSET1 the inverse. 20 cycles. ---- */
static void spc_077C(void) {
    Spc *spc = spc_cpu();
    spc->a = spc_read8(dp(0x1A));  set_nz(spc->a);
    spc->a ^= 0xFF;  set_nz(spc->a);
    tset1(0x0046, false);
    spc_finish(3 + 2 + 6 + 5);
}

/* ---- $0764: set the driver up again and take a new song in. Both of its
 *      calls are handed to the chip rather than run nested, because the
 *      second of them, $0E9F, is the upload handshake: it spins on $00F4
 *      until the main processor puts $CC there, and the main processor only
 *      gets its turn between instructions of the chip. Run nested, that
 *      wait never ends -- it hung the driver, and the music scenario wrote
 *      3.5 GB of samples before it was stopped.
 *
 *      The cycle table said this routine was never executed, which was
 *      wrong: that table comes from one measuring run, and in the music
 *      scenario the chip arrives here three times. ---- */
static void spc_0764(void) {
    spc_call_handover(0, 0x11FE, 0x0767);
}

static void spc_0767(void) {
    spc_call_handover(0, 0x0E9F, 0x076A);
}

static void spc_076A(void) {
    Spc *spc = spc_cpu();
    spc_write8(dp(0x08), spc->a);
    spc_at(4);
    spc_jump(0x076C);
}

/* ---- $07C8: carry on only when $08 has its top bit set. Runs in no
 *      scenario of the tour. ---- */
static void spc_07C8(void) {
    Spc *spc = spc_cpu();
    spc->a = spc_read8(dp(0x08));  set_nz(spc->a);
    if (spc->n) {                                            /* BMI $07DB */
        spc_at(3 + 4);
        spc_jump(0x07DB);
        return;
    }
    spc_finish(3 + 2 + 5);
}

/* ---- $0784: wipe the slate. Eight voices, from the last down, each get
 *      $FF in $0301+X and whatever $0994 answers in six more places; then
 *      the driver's own counters go to that same value and the two volumes
 *      to $C0 and $20. The loop runs eight times because $47 starts at $80
 *      and is shifted down to nothing. ---- */
static void spc_0784(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->x = 0x0E;  set_nz(0x0E);                            t += 2;
    spc_write8(dp(0x47), 0x80);                              t += 5;
    for (;;) {
        spc->a = 0xFF;  set_nz(0xFF);                        t += 2;
        spc_write8((uint16_t)(0x0301 + spc->x), spc->a);     t += 6;
        spc->a = 0x0A;  set_nz(0x0A);                        t += 2;
        spc_at(t + 6);  spc_call(0x0994);                    t += 8;
        spc_write8((uint16_t)(0x0211 + spc->x), spc->a);     t += 6;
        spc_write8((uint16_t)(0x0381 + spc->x), spc->a);     t += 6;
        spc_write8((uint16_t)(0x02F0 + spc->x), spc->a);     t += 6;
        spc_write8((uint16_t)(0x0280 + spc->x), spc->a);     t += 6;
        spc_write8((uint16_t)(0x0400 + spc->x), spc->a);     t += 6;
        spc_write8(dp((uint8_t)(0xB1 + spc->x)), spc->a);    t += 5;
        spc_write8(dp((uint8_t)(0xC1 + spc->x)), spc->a);    t += 5;
        spc->x = (uint8_t)(spc->x - 1);  set_nz(spc->x);     t += 2;
        spc->x = (uint8_t)(spc->x - 1);  set_nz(spc->x);     t += 2;
        {   uint16_t at = dp(0x47);                          /* LSR $47 */
            uint8_t v = spc_read8(at);
            spc->c = (v & 1) != 0;
            v = (uint8_t)(v >> 1);
            spc_write8(at, v);  set_nz(v);      }            t += 4;
        if (spc->z) { t += 2; break; }                       /* BNE $0789 */
        t += 4;
    }
    spc_write8(dp(0x5A), spc->a);                            t += 4;
    spc_write8(dp(0x68), spc->a);                            t += 4;
    spc_write8(dp(0x54), spc->a);                            t += 4;
    spc_write8(dp(0x50), spc->a);                            t += 4;
    spc_write8(dp(0x42), spc->a);                            t += 4;
    spc_write8(dp(0x5F), spc->a);                            t += 4;
    spc_write8(dp(0x59), 0xC0);                              t += 5;
    spc_write8(dp(0x53), 0x20);                              t += 5;
    spc_finish(t + 5);
}

/* ---- $08D2: the three sliding volumes -- the one at $52, the pair at $60
 *      and $62, and the one at $58 -- each step towards where they are
 *      going while their counter at $54, $68 or $5A lasts. None of the
 *      three is ever sliding in any scenario of the tour, so all three
 *      bodies are translated from the code alone.
 *      Then every voice whose $31+X is set is handed to $0BFE. ---- */
static void spc_08D2(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = spc_read8(dp(0x54));  set_nz(spc->a);           t += 3;
    if (spc->a != 0) {                                       /* BEQ $08E1 */
        t += 2;
        movw_in(0x56);                                       t += 5;
        addw_ya(read_dp16(0x52));                            t += 5;
        if (!dbnz(0x54)) {                                   /* DBNZ $08DF */
            t += 5;
            movw_in(0x54);                                   t += 5;
        } else {
            t += 7;
        }
        movw_out(0x52);                                      t += 5;
    } else {
        t += 4;
    }
    spc->a = spc_read8(dp(0x68));  set_nz(spc->a);           t += 3;
    if (spc->a != 0) {                                       /* BEQ $08FA */
        t += 2;
        movw_in(0x64);                                       t += 5;
        addw_ya(read_dp16(0x60));                            t += 5;
        movw_out(0x60);                                      t += 5;
        movw_in(0x66);                                       t += 5;
        addw_ya(read_dp16(0x62));                            t += 5;
        if (!dbnz(0x68)) {                                   /* DBNZ $08F8 */
            t += 5;
            movw_in(0x68);                                   t += 5;
            movw_out(0x60);                                  t += 5;
            spc->y = spc_read8(dp(0x6A));  set_nz(spc->y);   t += 3;
        } else {
            t += 7;
        }
        movw_out(0x62);                                      t += 5;
    } else {
        t += 4;
    }
    spc->a = spc_read8(dp(0x5A));  set_nz(spc->a);           t += 3;
    if (spc->a != 0) {                                       /* BEQ $090C */
        t += 2;
        movw_in(0x5C);                                       t += 5;
        addw_ya(read_dp16(0x58));                            t += 5;
        if (!dbnz(0x5A)) {                                   /* DBNZ $0907 */
            t += 5;
            movw_in(0x5A);                                   t += 5;
        } else {
            t += 7;
        }
        movw_out(0x58);                                      t += 5;
        spc_write8(dp(0x5E), 0xFF);                          t += 5;
    } else {
        t += 4;
    }
    /* $090C: every voice that has something queued */
    spc->x = 0x00;  set_nz(0x00);                            t += 2;
    spc_write8(dp(0x47), 0x01);                              t += 5;
    for (;;) {
        spc->a = spc_read8(dp((uint8_t)(0x31 + spc->x)));
        set_nz(spc->a);                                      t += 4;
        if (spc->a != 0) {
            t += 2;
            spc_at(t + 6);  spc_call(0x0BFE);                t += 8;
        } else {
            t += 4;
        }
        spc->x = (uint8_t)(spc->x + 1);  set_nz(spc->x);     t += 2;
        spc->x = (uint8_t)(spc->x + 1);  set_nz(spc->x);     t += 2;
        {   uint16_t at = dp(0x47);                          /* ASL $47 */
            uint8_t v = spc_read8(at);
            spc->c = (v & 0x80) != 0;
            v = (uint8_t)(v << 1);
            spc_write8(at, v);  set_nz(v);      }            t += 4;
        if (spc->z) { t += 2; break; }                       /* BNE $0911 */
        t += 4;
    }
    spc_finish(t + 5);
}

/* ---- $07CD: the driver's main loop, and the last routine of it to come
 *      across. The main processor leaves a byte at $00; this takes it,
 *      keeps it at $08, echoes it back on port 0 so the other side knows it
 *      arrived, and then decides what it means. $F0, $F1 and $FF are
 *      commands of their own; anything at or above what $04D4 holds is
 *      handed to $07C8; anything else is a song to start.
 *
 *      It is registered in five pieces, cut where the chip's own flow comes
 *      back in from elsewhere -- $07DB from $07C8, $07F6 from four places,
 *      $081D from the first dispatch, $084D from the second. The echo on
 *      port 0 at $07D3 goes on the cycle the chip makes it, since the main
 *      processor is watching that port. ---- */
static void spc_07CD(void) {
    Spc *spc = spc_cpu();
    spc->y = spc_read8(dp(0x08));  set_nz(spc->y);           /* 3 */
    spc->a = spc_read8(dp(0x00));  set_nz(spc->a);           /* 3 */
    spc_write8(dp(0x08), spc->a);                            /* 4 */
    spc_at(13);  spc_read8(0x00F4);                /* MOV !$00F4,A: the echo */
    spc_write8(0x00F4, spc->a);                              /* 5 -> 15 */
    cmp_a(spc_read8(0x04D4));                                /* 4 -> 19 */
    if (spc->c) {                                            /* BCS $07C8 */
        spc_at(23);
        spc_jump(0x07C8);
        return;
    }
    spc_at(21);
    spc_jump(0x07DB);
}

/* $07DB: what the byte means. $07BF and $07C2 are each a single JMP, taken
 * here with their three cycles rather than handed back to the chip. */
static void spc_07DB(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    bool second = cmp_a(0xF0) == 0;                          t += 2;
    if (second) { spc_at(t + 4); spc_jump(0x077C); return; }  /* BEQ $077C */
    t += 2;
    bool silence = cmp_a(0xF1) == 0;                         t += 2;
    if (!silence) {
        t += 2;
        if (cmp_a(0xFF) == 0) {                              /* BEQ $07BF */
            spc_at(t + 2 + 4 + 3);
            spc_jump(0x0764);                                /* JMP $0764 */
            return;
        }
        t += 2 + 2;
        cmp_y(spc_read8(dp(0x00)));                          t += 3;
        if (!spc->z) {                                       /* BNE $07C2 */
            spc_at(t + 4 + 3);
            spc_jump(0x076C);                                /* JMP $076C */
            return;
        }
        t += 2;
    } else {
        t += 4;
    }
    /* $07EB */
    spc->a = spc_read8(dp(0x04));  set_nz(spc->a);           t += 3;
    if (spc->a == 0) { spc_finish(t + 4 + 5); return; }      /* BEQ $07BE */
    t += 2;
    spc->a = spc_read8(dp(0x0C));  set_nz(spc->a);           t += 3;
    if (spc->a == 0) {                                       /* BEQ $084D */
        spc_at(t + 4);
        spc_jump(0x084D);
        return;
    }
    t += 2;
    if (dbnz(0x0C)) {                                        /* DBNZ $0784 */
        spc_at(t + 7);
        spc_jump(0x0784);
        return;
    }
    spc_at(t + 5);
    spc_jump(0x07F6);
}

/* $07F6: read the queued commands through $0756 until there are none, and
 * act on the ones that set the mute mark at $1B or step the counter at
 * $42. The two sides at $0806 run in no scenario of the tour. */
static void spc_07F6(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    for (;;) {
        spc_at(t + 6);  spc_call(0x0756);                    t += 8;
        if (spc->z) {                                        /* BNE $081D */
            t += 2;
            spc->y = spc->a;  set_nz(spc->y);                t += 2;
            if (spc->z) {                                    /* BEQ $07C5 */
                spc_at(t + 4 + 3);
                spc_jump(0x076C);                            /* JMP $076C */
                return;
            }
            t += 2;
            bool mute = cmp_a(0x80) == 0;                    t += 2;
            if (!mute) {
                t += 2;
                bool unmute = cmp_a(0x81) == 0;              t += 2;
                if (!unmute) {                               /* BNE $080C */
                    t += 4;
                    {   uint16_t at = dp(0x42);              /* DEC $42 */
                        uint8_t v = (uint8_t)(spc_read8(at) - 1);
                        spc_write8(at, v);  set_nz(v);  }    t += 4;
                    if (spc->n) {                            /* BPL $0812 */
                        t += 2;
                        spc_write8(dp(0x42), spc->a);        t += 4;
                    } else {
                        t += 4;
                    }
                    spc_at(t + 6);  spc_call(0x0756);        t += 8;
                    spc->x = spc_read8(dp(0x42));  set_nz(spc->x);
                                                             t += 3;
                    if (spc->z) { t += 4; continue; }        /* BEQ $07F6 */
                    t += 2;
                    movw_out(0x40);                          t += 5;
                    t += 4;                                  /* BRA $07F6 */
                    continue;
                }
                t += 2;
                spc->a = 0x00;  set_nz(0x00);                t += 2;
            } else {
                t += 4;
            }
            spc_write8(dp(0x1B), spc->a);                    t += 4;
            t += 4;                                          /* BRA $07F6 */
            continue;
        }
        t += 4;                                              /* BNE taken */
        break;
    }
    spc_at(t);
    spc_jump(0x081D);
}

/* $081D: a new sequence. Sixteen bytes of it are copied into $0030, and
 * every voice is given a fresh start -- $80+X, $90+X and $91+X cleared and
 * $70+X set to one, with $093B called for any voice whose sample is not
 * yet set. */
static void spc_081D(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    movw_out(0x16);                                          t += 5;
    spc->y = 0x0F;  set_nz(0x0F);                            t += 2;
    for (;;) {                                               /* $0821 */
        spc->a = spc_read8((uint16_t)(read_dp16(0x16) + spc->y));
        set_nz(spc->a);                                      t += 6;
        spc_write8((uint16_t)(0x0030 + spc->y), spc->a);     t += 6;
        spc->y = (uint8_t)(spc->y - 1);  set_nz(spc->y);     t += 2;
        if (spc->n) { t += 2; break; }                       /* BPL $0821 */
        t += 4;
    }
    spc->x = 0x00;  set_nz(0x00);                            t += 2;
    spc_write8(dp(0x47), 0x01);                              t += 5;
    for (;;) {                                               /* $082E */
        spc->a = spc_read8(dp((uint8_t)(0x31 + spc->x)));
        set_nz(spc->a);                                      t += 4;
        if (spc->a != 0) {
            t += 2;
            spc->a = spc_read8((uint16_t)(0x0211 + spc->x));
            set_nz(spc->a);                                  t += 5;
            if (spc->a == 0) {
                t += 2;
                spc->a = 0x00;  set_nz(0x00);                t += 2;
                spc_at(t + 6);  spc_call(0x093B);            t += 8;
            } else {
                t += 4;
            }
        } else {
            t += 4;
        }
        spc->a = 0x00;  set_nz(0x00);                        t += 2;
        spc_write8(dp((uint8_t)(0x80 + spc->x)), spc->a);    t += 5;
        spc_write8(dp((uint8_t)(0x90 + spc->x)), spc->a);    t += 5;
        spc_write8(dp((uint8_t)(0x91 + spc->x)), spc->a);    t += 5;
        spc->a = (uint8_t)(spc->a + 1);  set_nz(spc->a);     t += 2;
        spc_write8(dp((uint8_t)(0x70 + spc->x)), spc->a);    t += 5;
        spc->x = (uint8_t)(spc->x + 1);  set_nz(spc->x);     t += 2;
        spc->x = (uint8_t)(spc->x + 1);  set_nz(spc->x);     t += 2;
        {   uint16_t at = dp(0x47);                          /* ASL $47 */
            uint8_t v = spc_read8(at);
            spc->c = (v & 0x80) != 0;
            v = (uint8_t)(v << 1);
            spc_write8(at, v);  set_nz(v);      }            t += 4;
        if (spc->z) { t += 2; break; }                       /* BNE $082E */
        t += 4;
    }
    spc_at(t);
    spc_jump(0x084D);
}

/* $084D: the round of all eight voices, and the busiest piece of the
 * driver. Each voice whose $31+X is set has its step counter at $70+X
 * counted down; when it runs out the next command is read through $0931 and
 * acted on -- a note goes to $065A, a command of $E0 or more through the
 * jump table at $091F, the end of a stretch loops back through $0230+X --
 * and then $0B42 carries the voice on. The side at $0884, which splits a
 * byte into two table lookups at $6F00 and $6F08, runs in no scenario of
 * the tour. */
static void spc_084D(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->x = 0x00;  set_nz(0x00);                            t += 2;
    spc_write8(dp(0x5E), spc->x);                            t += 4;
    spc_write8(dp(0x47), 0x01);                              t += 5;

voice:                                                       /* $0854 */
    spc_write8(dp(0x44), spc->x);                            t += 4;
    spc->a = spc_read8(dp((uint8_t)(0x31 + spc->x)));
    set_nz(spc->a);                                          t += 4;
    if (spc->a == 0) { t += 4; goto next; }                  /* BEQ $08CC */
    t += 2;
    {   uint16_t at = dp((uint8_t)(0x70 + spc->x));           /* DEC $70+X */
        uint8_t v = (uint8_t)(spc_read8(at) - 1);
        spc_write8(at, v);  set_nz(v);          }            t += 5;
    if (!spc->z) {                                           /* BNE $08C2 */
        t += 4;
        spc->a = spc_read8(dp(0x1B));  set_nz(spc->a);       t += 3;
        if (spc->a != 0) { t += 2; goto next; }              /* BNE $08CC */
        t += 2;
        spc_at(t + 6);  spc_call(0x0CB5);                    t += 8;
        goto tail;
    }
    t += 2;

step:                                                        /* $085E */
    spc_at(t + 6);  spc_call(0x0931);                        t += 8;
    if (spc->z) {                                            /* BNE $087A */
        t += 2;
        spc->a = spc_read8(dp((uint8_t)(0x80 + spc->x)));
        set_nz(spc->a);                                      t += 4;
        if (spc->a == 0) {                                   /* BEQ $07F6 */
            spc_at(t + 4);
            spc_jump(0x07F6);
            return;
        }
        t += 2;
        spc_at(t + 6);  spc_call(0x0A82);                    t += 8;
        {   uint16_t at = dp((uint8_t)(0x80 + spc->x));       /* DEC $80+X */
            uint8_t v = (uint8_t)(spc_read8(at) - 1);
            spc_write8(at, v);  set_nz(v);      }            t += 5;
        if (!spc->z) { t += 4; goto step; }                  /* BNE $085E */
        t += 2;
        spc->a = spc_read8((uint16_t)(0x0230 + spc->x));
        set_nz(spc->a);                                      t += 5;
        spc_write8(dp((uint8_t)(0x30 + spc->x)), spc->a);    t += 5;
        spc->a = spc_read8((uint16_t)(0x0231 + spc->x));
        set_nz(spc->a);                                      t += 5;
        spc_write8(dp((uint8_t)(0x31 + spc->x)), spc->a);    t += 5;
        t += 4;                                              /* BRA $085E */
        goto step;
    }
    t += 4;

    /* $087A */
    if (!spc->n) {                                           /* BMI $089C */
        t += 2;
        spc_write8((uint16_t)(0x0200 + spc->x), spc->a);     t += 6;
        spc_at(t + 6);  spc_call(0x0931);                    t += 8;
        if (!spc->n) {                                       /* BMI $089C */
            t += 2;
            spc_push8(spc->a);                               t += 4;
            spc->a = (uint8_t)((spc->a >> 4) | (spc->a << 4));   /* XCN */
            set_nz(spc->a);                                  t += 5;
            spc->a &= 0x07;  set_nz(spc->a);                 t += 2;
            spc->y = spc->a;  set_nz(spc->y);                t += 2;
            spc->a = spc_read8((uint16_t)(0x6F00 + spc->y));
            set_nz(spc->a);                                  t += 5;
            spc_write8((uint16_t)(0x0201 + spc->x), spc->a); t += 6;
            spc->a = spc_pop8();                             t += 4;
            spc->a &= 0x0F;  set_nz(spc->a);                 t += 2;
            spc->y = spc->a;  set_nz(spc->y);                t += 2;
            spc->a = spc_read8((uint16_t)(0x6F08 + spc->y));
            set_nz(spc->a);                                  t += 5;
            spc_write8((uint16_t)(0x0210 + spc->x), spc->a); t += 6;
            spc_at(t + 6);  spc_call(0x0931);                t += 8;
        } else {
            t += 4;
        }
    } else {
        t += 4;
    }

    /* $089C */
    cmp_a(0xE0);                                             t += 2;
    if (spc->c) {                                            /* BCC $08A5 */
        t += 2;
        spc_at(t + 6);  spc_call(0x091F);                    t += 8;
        t += 4;                                              /* BRA $085E */
        goto step;
    }
    t += 4;
    spc->a = spc_read8((uint16_t)(0x0400 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc->a |= spc_read8(dp(0x1B));  set_nz(spc->a);          t += 3;
    if (spc->a == 0) {                                       /* BNE $08B0 */
        t += 2;
        spc->a = spc->y;  set_nz(spc->a);                    t += 2;
        spc_at(t + 6);  spc_call(0x065A);                    t += 8;
    } else {
        t += 4;
    }
    /* $08B0 */
    spc->a = spc_read8((uint16_t)(0x0200 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc_write8(dp((uint8_t)(0x70 + spc->x)), spc->a);        t += 5;
    spc->y = spc->a;  set_nz(spc->y);                        t += 2;
    spc->a = spc_read8((uint16_t)(0x0201 + spc->x));
    set_nz(spc->a);                                          t += 5;
    mul_ya();                                                t += 9;
    spc->a = spc->y;  set_nz(spc->a);                        t += 2;
    if (spc->a == 0) {                                       /* BNE $08BE */
        t += 2;
        spc->a = (uint8_t)(spc->a + 1);  set_nz(spc->a);     t += 2;
    } else {
        t += 4;
    }
    spc_write8(dp((uint8_t)(0x71 + spc->x)), spc->a);        t += 5;
    t += 4;                                                  /* BRA $08C9 */

tail:                                                        /* $08C9 */
    spc_at(t + 6);  spc_call(0x0B42);                        t += 8;

next:                                                        /* $08CC */
    spc->x = (uint8_t)(spc->x + 1);  set_nz(spc->x);         t += 2;
    spc->x = (uint8_t)(spc->x + 1);  set_nz(spc->x);         t += 2;
    {   uint16_t at = dp(0x47);                              /* ASL $47 */
        uint8_t v = spc_read8(at);
        spc->c = (v & 0x80) != 0;
        v = (uint8_t)(v << 1);
        spc_write8(at, v);  set_nz(v);          }            t += 4;
    if (!spc->z) { t += 4; goto voice; }                     /* BNE $0854 */
    t += 2;
    spc_at(t);
    spc_jump(0x08D2);
}

/* ---- $0500: where the chip starts once the driver has been uploaded. It
 *      sets its own stack, wipes the first $E0 bytes of the direct page,
 *      and hands $1430 the slate to clear; then three volumes go to the
 *      mixer through $074F, the timer is set to tick every 16 steps of its
 *      divider, and the loop starts.
 *      The two writes to $00F1 and the one to $00FA go on the cycle the
 *      chip makes them: the first clears both pairs of communication ports,
 *      which the main processor can see, and the others set the timer this
 *      whole driver runs on. ---- */
static void spc_0500(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->p = false;                                          t += 2;
    spc->x = 0xCF;  set_nz(0xCF);                            t += 2;
    spc->sp = spc->x;                                        t += 2;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    spc->x = spc->a;  set_nz(spc->x);                        t += 2;
    for (;;) {                                     /* clear $00..$DF */
        spc_write8(dp(spc->x), spc->a);                      t += 4;
        spc->x = (uint8_t)(spc->x + 1);
        cmp_x(0xE0);                                         t += 2;
        if (spc->z) { t += 2; break; }                       /* BNE $0507 */
        t += 4;
    }
    spc_at(t + 6);  spc_call(0x1430);                        t += 8;
    spc->a = 0x55;  set_nz(0x55);                            t += 2;
    spc_write8(dp(0x18), spc->a);                            t += 4;
    spc_write8(dp(0x19), spc->a);                            t += 4;
    spc->a = (uint8_t)(spc->a + 1);  set_nz(spc->a);         t += 2;
    spc_at(t + 6);  spc_call(0x0AEA);                        t += 8;
    {   uint16_t at = dp(0x48);                              /* SET1 $48.5 */
        spc_write8(at, (uint8_t)(spc_read8(at) | 0x20));  }  t += 4;
    spc->a = 0x70;  set_nz(0x70);                            t += 2;
    spc->y = 0x0C;  set_nz(0x0C);                            t += 2;
    spc_at(t + 6);  spc_call(0x074F);                        t += 8;
    spc->y = 0x1C;  set_nz(0x1C);                            t += 2;
    spc_at(t + 6);  spc_call(0x074F);                        t += 8;
    spc->a = 0x6C;  set_nz(0x6C);                            t += 2;
    spc->y = 0x5D;  set_nz(0x5D);                            t += 2;
    spc_at(t + 6);  spc_call(0x074F);                        t += 8;
    spc->a = 0xF0;  set_nz(0xF0);                            t += 2;
    spc_at(t + 3);  spc_read8(0x00F1);             /* the ports are cleared */
    spc_write8(0x00F1, spc->a);                              t += 5;
    spc->a = 0x10;  set_nz(0x10);                            t += 2;
    spc_at(t + 3);  spc_read8(0x00FA);             /* timer 0's target */
    spc_write8(0x00FA, spc->a);                              t += 5;
    spc_write8(dp(0x53), spc->a);                            t += 4;
    spc->a = 0x01;  set_nz(0x01);                            t += 2;
    spc_at(t + 3);  spc_read8(0x00F1);             /* and the timer is on */
    spc_write8(0x00F1, spc->a);                              t += 5;
    if (spc->z) {                                  /* BNE $0544: A is 1, so
                                                    * this never happens */
        spc_at(t + 2 + 3);
        spc_jump(0x05EC);
        return;
    }
    spc_at(t + 4);
    spc_jump(0x0544);
}

/* ---- $0544: the top of the tick. When $1B says everything is muted the
 *      whole round of voices is skipped and only $07CD is asked what the
 *      main processor wants; otherwise Y is set to ten and the mixer's
 *      registers are written. ---- */

/* ---- $054A: ten of the mixer's registers, written from the two tables at
 *      $0E65 and $0E6F -- the first says which register, the second where
 *      in the direct page its value lives. Registers 6 through 10 are
 *      written every tick; the first five only while $4C has not caught up
 *      with $4D and its top bit is clear, which is how a song fades in.
 *      Both writes go on the cycle the chip makes them, because the mixer
 *      reads them on its own clock. ---- */

/* ---- $0568: stir the two bytes at $18 and $19. They are the driver's
 *      source of chance -- the gnats and the animation lean on it -- and
 *      the stirring is the oldest trick there is: exclusive-or the two,
 *      shift twice, flip the carry and rotate it back through both. ---- */

/* ---- $0577: wait for the timer. This is the driver's heartbeat and by
 *      far the busiest thing it does -- seven million turns of it over the
 *      five scenarios. Reading $00FD clears the counter, so the loop reads
 *      it until it finds something there, and what it finds is how many
 *      ticks have gone by since the last round.
 *      It can be translated at all because the clock it waits on is the
 *      chip's own: every read spends a cycle, and the timer advances on
 *      those same cycles. A wait on the other processor could not be
 *      written this way -- see the boundary rule. ---- */


/* ---- The tick loop, $0541-$060F.
 *
 *      This is where the driver spends its life, and it is translated
 *      differently from everything above it: one function a block, entered
 *      on the chip's own pc, running a single instruction and handing the
 *      turn back at the next boundary. It reads as a whole, but it keeps
 *      the chip's boundaries -- and in this loop the boundaries carry
 *      timing. Collapsing even two instructions into one turn moves the
 *      sound by about fourteen cycles. That was measured three ways, and
 *      docs/SOUND_DRIVER.md has the figures.
 *
 *      For the same reason every CALL in here hands over instead of running
 *      the callee nested: nested is one turn where the chip had as many as
 *      the callee has instructions. The return address is an entry of the
 *      block, so the chip comes back into the switch below.
 *
 *      $058A-$0591 is left out on purpose. $0587 jumps over it, and nothing
 *      in the chip's whole 64 KiB jumps or calls $058A, so it never runs --
 *      nor does $0612, which only $0591 calls. Leaving an address out is
 *      safe by construction: the chip interprets what is not registered.
 *                                                                      ---- */

static void lsr_a(void) {
    Spc *spc = spc_cpu();
    spc->c = (spc->a & 1) != 0;
    spc->a >>= 1;
    set_nz(spc->a);
}

static void ror_dp(uint8_t offset) {
    Spc *spc = spc_cpu();
    uint16_t at = dp(offset);
    uint8_t v = spc_read8(at);
    bool carry = (v & 1) != 0;
    v = (uint8_t)((v >> 1) | (spc->c ? 0x80 : 0));
    spc->c = carry;
    spc_write8(at, v);
    set_nz(v);
}

/* CMP $4C,$4D: the beat counter against the one the song wants. The chip
 * takes the source byte first and the destination second. */
static void cmp_dp_dp(uint8_t dst_off, uint8_t src_off) {
    Spc *spc = spc_cpu();
    uint8_t dst = spc_read8(dp(dst_off));
    uint8_t src = spc_read8(dp(src_off));
    int r = dst + (uint8_t)(src ^ 0xff) + 1;
    spc->c = r > 0xff;
    set_nz((uint8_t)r);
}

/* MOV !a,A stores, but the chip reads the destination first. */
static void store_abs(uint16_t at, uint8_t val) {
    spc_at(3);
    spc_read8(at);
    spc_write8(at, val);
}

/* ---- $0541-$0548: the top of the tick. $1B is the flag that says the
 *      driver should stop; while it is zero the loop runs, and Y is loaded
 *      with ten, one for each of the mixer registers below. ---- */
static void spc_0544_tick(void) {
    Spc *spc = spc_cpu();
    switch (spc->pc) {
    case 0x0541:                                   /* JMP $05EC */
        spc_at(3);  spc_jump(0x05EC);  return;
    case 0x0544:                                   /* MOV A,$1B */
        spc->a = spc_read8(dp(0x1B));  set_nz(spc->a);
        spc_at(3);  spc_jump(0x0546);  return;
    case 0x0546:                                   /* BNE $0541 */
        if (!spc->z) { spc_at(4);  spc_jump(0x0541); }
        else         { spc_at(2);  spc_jump(0x0548); }
        return;
    case 0x0548:                                   /* MOV Y,#$0A */
        spc->y = 0x0A;  set_nz(0x0A);
        spc_at(2);  spc_jump(0x054A);  return;
    default: return;
    }
}

/* ---- $054A-$0566: ten turns down the tables at $0E65 and $0E6F, writing
 *      a DSP register each time -- the address to $00F2 and the value to
 *      $00F3. Turn five and the turns above it are skipped while the beat
 *      counter at $4C has not caught up with $4D, which is how a voice is
 *      held silent. ---- */
static void spc_054A_mixer(void) {
    Spc *spc = spc_cpu();
    switch (spc->pc) {
    case 0x054A:                                   /* CMP Y,#$05 */
        cmp_y(0x05);
        spc_at(2);  spc_jump(0x054C);  return;
    case 0x054C:                                   /* BEQ $0555 */
        if (spc->z) { spc_at(4);  spc_jump(0x0555); }
        else        { spc_at(2);  spc_jump(0x054E); }
        return;
    case 0x054E:                                   /* BCS $0558 */
        if (spc->c) { spc_at(4);  spc_jump(0x0558); }
        else        { spc_at(2);  spc_jump(0x0550); }
        return;
    case 0x0550:                                   /* CMP $4C,$4D */
        cmp_dp_dp(0x4C, 0x4D);
        spc_at(6);  spc_jump(0x0553);  return;
    case 0x0553:                                   /* BNE $0566 */
        if (!spc->z) { spc_at(4);  spc_jump(0x0566); }
        else         { spc_at(2);  spc_jump(0x0555); }
        return;
    case 0x0555:                                   /* BBS $4C.7,$0566 */
        if ((spc_read8(dp(0x4C)) & 0x80) != 0) { spc_at(7);  spc_jump(0x0566); }
        else                                   { spc_at(5);  spc_jump(0x0558); }
        return;
    case 0x0558:                                   /* MOV A,!$0E65+Y */
        spc->a = spc_read8((uint16_t)(0x0E65 + spc->y));  set_nz(spc->a);
        spc_at(5);  spc_jump(0x055B);  return;
    case 0x055B:                                   /* MOV !$00F2,A */
        store_abs(0x00F2, spc->a);
        spc_at(5);  spc_jump(0x055E);  return;
    case 0x055E:                                   /* MOV A,!$0E6F+Y */
        spc->a = spc_read8((uint16_t)(0x0E6F + spc->y));  set_nz(spc->a);
        spc_at(5);  spc_jump(0x0561);  return;
    case 0x0561:                                   /* MOV X,A */
        spc->x = spc->a;  set_nz(spc->x);
        spc_at(2);  spc_jump(0x0562);  return;
    case 0x0562:                                   /* MOV A,(X) */
        spc->a = spc_read8(dp(spc->x));  set_nz(spc->a);
        spc_at(3);  spc_jump(0x0563);  return;
    case 0x0563:                                   /* MOV !$00F3,A */
        store_abs(0x00F3, spc->a);
        spc_at(5);  spc_jump(0x0566);  return;
    case 0x0566:                                   /* DBNZ Y,$054A */
        spc->y = (uint8_t)(spc->y - 1);            /* DBNZ sets no flags */
        if (spc->y != 0) { spc_at(6);  spc_jump(0x054A); }
        else             { spc_at(4);  spc_jump(0x0568); }
        return;
    default: return;
    }
}

/* ---- $0568-$0575: stir the two bytes at $18 and $19. The driver uses them
 *      as its source of chance -- which is why $45 and $46 are cleared with
 *      Y first, whatever Y happened to end on. ---- */
static void spc_0568_stir(void) {
    Spc *spc = spc_cpu();
    switch (spc->pc) {
    case 0x0568:                                   /* MOV $45,Y */
        spc_write8(dp(0x45), spc->y);
        spc_at(4);  spc_jump(0x056A);  return;
    case 0x056A:                                   /* MOV $46,Y */
        spc_write8(dp(0x46), spc->y);
        spc_at(4);  spc_jump(0x056C);  return;
    case 0x056C:                                   /* MOV A,$18 */
        spc->a = spc_read8(dp(0x18));  set_nz(spc->a);
        spc_at(3);  spc_jump(0x056E);  return;
    case 0x056E:                                   /* EOR A,$19 */
        spc->a ^= spc_read8(dp(0x19));  set_nz(spc->a);
        spc_at(3);  spc_jump(0x0570);  return;
    case 0x0570:  lsr_a();  spc_at(2);  spc_jump(0x0571);  return;
    case 0x0571:  lsr_a();  spc_at(2);  spc_jump(0x0572);  return;
    case 0x0572:                                   /* NOTC */
        spc->c = !spc->c;
        spc_at(3);  spc_jump(0x0573);  return;
    case 0x0573:  ror_dp(0x18);  spc_at(4);  spc_jump(0x0575);  return;
    case 0x0575:  ror_dp(0x19);  spc_at(4);  spc_jump(0x0577);  return;
    default: return;
    }
}

/* ---- $0577-$0587: wait for timer 0, then spend what it counted. Reading
 *      $00FD clears the counter, so the loop at $0577 turns until the timer
 *      has ticked at least once and Y comes back with how many. Y times $20
 *      goes into the accumulator at $43; when that overflows a byte, the
 *      tick is a short one and the voices are skipped. ---- */
static void spc_0577_beat(void) {
    Spc *spc = spc_cpu();
    switch (spc->pc) {
    case 0x0577:                                   /* MOV Y,!$00FD */
        spc_at(3);
        spc->y = spc_read8(0x00FD);  set_nz(spc->y);
        spc_at(4);  spc_jump(0x057A);  return;
    case 0x057A:                                   /* BEQ $0577 */
        if (spc->z) { spc_at(4);  spc_jump(0x0577); }
        else        { spc_at(2);  spc_jump(0x057C); }
        return;
    case 0x057C:                                   /* PUSH Y */
        spc_push8(spc->y);
        spc_at(4);  spc_jump(0x057D);  return;
    case 0x057D:                                   /* MOV A,#$20 */
        spc->a = 0x20;  set_nz(0x20);
        spc_at(2);  spc_jump(0x057F);  return;
    case 0x057F:                                   /* MUL YA */
        mul_ya();
        spc_at(9);  spc_jump(0x0580);  return;
    case 0x0580:                                   /* CLRC */
        spc->c = false;
        spc_at(2);  spc_jump(0x0581);  return;
    case 0x0581:                                   /* ADC A,$43 */
        adc_a(spc_read8(dp(0x43)));
        spc_at(3);  spc_jump(0x0583);  return;
    case 0x0583:                                   /* MOV $43,A */
        spc_write8(dp(0x43), spc->a);
        spc_at(4);  spc_jump(0x0585);  return;
    case 0x0585:                                   /* BCC $05E1 */
        if (!spc->c) { spc_at(4);  spc_jump(0x05E1); }
        else         { spc_at(2);  spc_jump(0x0587); }
        return;
    case 0x0587:                                   /* JMP $0594 */
        spc_at(3);  spc_jump(0x0594);  return;
    default: return;
    }
}

/* ---- $0594-$05B6: one round of the voices. $04 says which kind of song is
 *      playing; one has its own three routines in the $24xx block, anything
 *      else goes to $10CF below. Either way the three answers come back
 *      through the port handshake at $063B and land in $04B1..$04B3. ---- */
static void spc_0594_voices(void) {
    Spc *spc = spc_cpu();
    switch (spc->pc) {
    case 0x0594:  spc_call_handover(0, 0x1395, 0x0597);  return;
    case 0x0597:                                   /* MOV A,$04 */
        spc->a = spc_read8(dp(0x04));  set_nz(spc->a);
        spc_at(3);  spc_jump(0x0599);  return;
    case 0x0599:                                   /* CMP A,#$01 */
        cmp_a(0x01);
        spc_at(2);  spc_jump(0x059B);  return;
    case 0x059B:                                   /* BNE $05B9 */
        if (!spc->z) { spc_at(4);  spc_jump(0x05B9); }
        else         { spc_at(2);  spc_jump(0x059D); }
        return;
    case 0x059D:  spc_call_handover(0, 0x248F, 0x05A0);  return;
    case 0x05A0:                                   /* MOV X,#$01 */
        spc->x = 0x01;  set_nz(0x01);
        spc_at(2);  spc_jump(0x05A2);  return;
    case 0x05A2:  spc_call_handover(0, 0x063B, 0x05A5);  return;
    case 0x05A5:                                   /* MOV !$04B1,A */
        store_abs(0x04B1, spc->a);
        spc_at(5);  spc_jump(0x05A8);  return;
    case 0x05A8:  spc_call_handover(0, 0x24A0, 0x05AB);  return;
    case 0x05AB:                                   /* MOV X,#$02 */
        spc->x = 0x02;  set_nz(0x02);
        spc_at(2);  spc_jump(0x05AD);  return;
    case 0x05AD:  spc_call_handover(0, 0x063B, 0x05B0);  return;
    case 0x05B0:                                   /* MOV !$04B2,A */
        store_abs(0x04B2, spc->a);
        spc_at(5);  spc_jump(0x05B3);  return;
    case 0x05B3:  spc_call_handover(0, 0x244B, 0x05B6);  return;
    case 0x05B6:                                   /* JMP $05D2 */
        spc_at(3);  spc_jump(0x05D2);  return;
    default: return;
    }
}

/* ---- $05B9-$05CF: the same round for every other kind of song. ---- */
static void spc_05B9_voices(void) {
    Spc *spc = spc_cpu();
    switch (spc->pc) {
    case 0x05B9:  spc_call_handover(0, 0x10CF, 0x05BC);  return;
    case 0x05BC:                                   /* MOV X,#$01 */
        spc->x = 0x01;  set_nz(0x01);
        spc_at(2);  spc_jump(0x05BE);  return;
    case 0x05BE:  spc_call_handover(0, 0x063B, 0x05C1);  return;
    case 0x05C1:                                   /* MOV !$04B1,A */
        store_abs(0x04B1, spc->a);
        spc_at(5);  spc_jump(0x05C4);  return;
    case 0x05C4:  spc_call_handover(0, 0x10E3, 0x05C7);  return;
    case 0x05C7:                                   /* MOV X,#$02 */
        spc->x = 0x02;  set_nz(0x02);
        spc_at(2);  spc_jump(0x05C9);  return;
    case 0x05C9:  spc_call_handover(0, 0x063B, 0x05CC);  return;
    case 0x05CC:                                   /* MOV !$04B2,A */
        store_abs(0x04B2, spc->a);
        spc_at(5);  spc_jump(0x05CF);  return;
    case 0x05CF:  spc_call_handover(0, 0x10F7, 0x05D2);  return;
    default: return;
    }
}

/* ---- $05D2-$05DF: the third answer, and then the beat counter at $4C is
 *      nudged one step closer to $4D. ---- */
static void spc_05D2_third(void) {
    Spc *spc = spc_cpu();
    switch (spc->pc) {
    case 0x05D2:                                   /* MOV X,#$03 */
        spc->x = 0x03;  set_nz(0x03);
        spc_at(2);  spc_jump(0x05D4);  return;
    case 0x05D4:  spc_call_handover(0, 0x063B, 0x05D7);  return;
    case 0x05D7:                                   /* MOV !$04B3,A */
        store_abs(0x04B3, spc->a);
        spc_at(5);  spc_jump(0x05DA);  return;
    case 0x05DA:                                   /* CMP $4C,$4D */
        cmp_dp_dp(0x4C, 0x4D);
        spc_at(6);  spc_jump(0x05DD);  return;
    case 0x05DD:                                   /* BEQ $05E1 */
        if (spc->z) { spc_at(4);  spc_jump(0x05E1); }
        else        { spc_at(2);  spc_jump(0x05DF); }
        return;
    case 0x05DF: {                                 /* INC $4C */
        uint16_t at = dp(0x4C);
        uint8_t v = (uint8_t)(spc_read8(at) + 1);
        spc_write8(at, v);  set_nz(v);
        spc_at(4);  spc_jump(0x05E1);  return; }
    default: return;
    }
}

/* ---- $05E1-$05EA: the second accumulator. The timer count pushed back at
 *      $057C comes off the stack and is spent against $53, the tempo, into
 *      $51. No overflow means there is still time in this tick, so the
 *      driver goes on to the step list at $05F6; an overflow sends it to
 *      $05EC to idle out the rest. ---- */
static void spc_05E1_tempo(void) {
    Spc *spc = spc_cpu();
    switch (spc->pc) {
    case 0x05E1:                                   /* MOV A,$53 */
        spc->a = spc_read8(dp(0x53));  set_nz(spc->a);
        spc_at(3);  spc_jump(0x05E3);  return;
    case 0x05E3:                                   /* POP Y */
        spc->y = spc_pop8();                       /* POP sets no flags */
        spc_at(4);  spc_jump(0x05E4);  return;
    case 0x05E4:                                   /* MUL YA */
        mul_ya();
        spc_at(9);  spc_jump(0x05E5);  return;
    case 0x05E5:                                   /* CLRC */
        spc->c = false;
        spc_at(2);  spc_jump(0x05E6);  return;
    case 0x05E6:                                   /* ADC A,$51 */
        adc_a(spc_read8(dp(0x51)));
        spc_at(3);  spc_jump(0x05E8);  return;
    case 0x05E8:                                   /* MOV $51,A */
        spc_write8(dp(0x51), spc->a);
        spc_at(4);  spc_jump(0x05EA);  return;
    case 0x05EA:                                   /* BCC $05F6 */
        if (!spc->c) { spc_at(4);  spc_jump(0x05F6); }
        else         { spc_at(2);  spc_jump(0x05EC); }
        return;
    default: return;
    }
}

/* ---- $05EC-$05F4: nothing left to do this tick. $07CD keeps the hardware
 *      fed and $063B answers the main processor, then back to the top. ---- */
static void spc_05EC_idle(void) {
    Spc *spc = spc_cpu();
    switch (spc->pc) {
    case 0x05EC:  spc_call_handover(0, 0x07CD, 0x05EF);  return;
    case 0x05EF:                                   /* MOV X,#$00 */
        spc->x = 0x00;  set_nz(0x00);
        spc_at(2);  spc_jump(0x05F1);  return;
    case 0x05F1:  spc_call_handover(0, 0x063B, 0x05F4);  return;
    case 0x05F4:                                   /* BRA $060F */
        spc_at(4);  spc_jump(0x060F);  return;
    default: return;
    }
}

/* ---- $05F6-$060A: the step list. $47 is walked as a single moving bit,
 *      eight turns, and every turn whose byte in $31+X is set calls $0D8E
 *      to take that step. ---- */
static void spc_05F6_steps(void) {
    Spc *spc = spc_cpu();
    switch (spc->pc) {
    case 0x05F6:                                   /* MOV A,$04 */
        spc->a = spc_read8(dp(0x04));  set_nz(spc->a);
        spc_at(3);  spc_jump(0x05F8);  return;
    case 0x05F8:                                   /* BEQ $060C */
        if (spc->z) { spc_at(4);  spc_jump(0x060C); }
        else        { spc_at(2);  spc_jump(0x05FA); }
        return;
    case 0x05FA:                                   /* MOV X,#$00 */
        spc->x = 0x00;  set_nz(0x00);
        spc_at(2);  spc_jump(0x05FC);  return;
    case 0x05FC:                                   /* MOV $47,#$01 */
        spc_read8(dp(0x47));                       /* read before write */
        spc_write8(dp(0x47), 0x01);
        spc_at(5);  spc_jump(0x05FF);  return;
    case 0x05FF:                                   /* MOV A,$31+X */
        spc->a = spc_read8(dp((uint8_t)(0x31 + spc->x)));  set_nz(spc->a);
        spc_at(4);  spc_jump(0x0601);  return;
    case 0x0601:                                   /* BEQ $0606 */
        if (spc->z) { spc_at(4);  spc_jump(0x0606); }
        else        { spc_at(2);  spc_jump(0x0603); }
        return;
    case 0x0603:  spc_call_handover(0, 0x0D8E, 0x0606);  return;
    case 0x0606:                                   /* INC X */
        spc->x = (uint8_t)(spc->x + 1);  set_nz(spc->x);
        spc_at(2);  spc_jump(0x0607);  return;
    case 0x0607:                                   /* INC X */
        spc->x = (uint8_t)(spc->x + 1);  set_nz(spc->x);
        spc_at(2);  spc_jump(0x0608);  return;
    case 0x0608: {                                 /* ASL $47 */
        uint16_t at = dp(0x47);
        uint8_t v = spc_read8(at);
        spc->c = (v & 0x80) != 0;
        v = (uint8_t)(v << 1);
        spc_write8(at, v);  set_nz(v);
        spc_at(4);  spc_jump(0x060A);  return; }
    case 0x060A:                                   /* BNE $05FF */
        if (!spc->z) { spc_at(4);  spc_jump(0x05FF); }
        else         { spc_at(2);  spc_jump(0x060C); }
        return;
    default: return;
    }
}

/* ---- $060C and $060F: both ways back to the top of the tick. ---- */
static void spc_060C_again(void) {
    Spc *spc = spc_cpu();
    switch (spc->pc) {
    case 0x060C:  spc_at(3);  spc_jump(0x0544);  return;
    case 0x060F:  spc_at(3);  spc_jump(0x0544);  return;
    default: return;
    }
}

/* ---- $0EB2-$0ED0: the upload handshake, and the loop the chip has been
 *      spending nearly all of its remaining time in. The main processor
 *      puts a byte in port 1 and a sequence number in port 0; the driver
 *      takes the byte to [$14]+Y and writes the number straight back to
 *      port 0 to say it has it. $0EC7 carries the destination into its next
 *      page when Y wraps.
 *
 *      This is the handshake itself, so it is the most boundary-sensitive
 *      code in the driver -- it is the shape of routine that, run nested
 *      inside one chip instruction, once spun until the disk filled. It is
 *      translated like the tick loop: an entry at every instruction, and
 *      every port touched on the cycle the chip touches it. The absolute
 *      reads land on cycle 3 of their four, and the write to port 0 reads
 *      its destination on 3 and writes on 4 of its five, because that is
 *      what spc.c does. Each cost was measured with SNESRECOMP_SPC_SPAN,
 *      and for $0EBA and $0EC5 both ways round were seen: two cycles
 *      falling through, four when taken. ---- */
static void spc_0EB2_upload(void) {
    Spc *spc = spc_cpu();
    switch (spc->pc) {
    case 0x0EB2:                                   /* MOV Y,!$00F4 */
        spc_at(3);
        spc->y = spc_read8(0x00F4);  set_nz(spc->y);
        spc_at(4);  spc_jump(0x0EB5);  return;
    case 0x0EB5:                                   /* BNE $0EB2 */
        if (!spc->z) { spc_at(4);  spc_jump(0x0EB2); }
        else         { spc_at(2);  spc_jump(0x0EB7); }
        return;
    case 0x0EB7:                                   /* CMP Y,!$00F4 */
        spc_at(3);
        cmp_y(spc_read8(0x00F4));
        spc_at(4);  spc_jump(0x0EBA);  return;
    case 0x0EBA:                                   /* BNE $0ECB */
        if (!spc->z) { spc_at(4);  spc_jump(0x0ECB); }
        else         { spc_at(2);  spc_jump(0x0EBC); }
        return;
    case 0x0EBC:                                   /* MOV A,!$00F5 -- the byte */
        spc_at(3);
        spc->a = spc_read8(0x00F5);  set_nz(spc->a);
        spc_at(4);  spc_jump(0x0EBF);  return;
    case 0x0EBF:                                   /* MOV !$00F4,Y -- got it */
        store_abs(0x00F4, spc->y);
        spc_at(5);  spc_jump(0x0EC2);  return;
    case 0x0EC2: {                                 /* MOV [$14]+Y,A */
        spc_at(2);                                 /* opcode and pointer */
        uint16_t at = (uint16_t)(read_dp16(0x14) + spc->y);
        spc_at(5);                                 /* the chip idles once */
        spc_read8(at);
        spc_write8(at, spc->a);
        spc_at(7);  spc_jump(0x0EC4);  return; }
    case 0x0EC4:                                   /* INC Y */
        spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);
        spc_at(2);  spc_jump(0x0EC5);  return;
    case 0x0EC5:                                   /* BNE $0EB7 */
        if (!spc->z) { spc_at(4);  spc_jump(0x0EB7); }
        else         { spc_at(2);  spc_jump(0x0EC7); }
        return;
    case 0x0EC7: {                                 /* INC $15 -- next page */
        uint16_t at = dp(0x15);
        uint8_t v = (uint8_t)(spc_read8(at) + 1);
        spc_write8(at, v);  set_nz(v);
        spc_at(4);  spc_jump(0x0EC9);  return; }
    case 0x0EC9:                                   /* BRA $0EB7 */
        spc_at(4);  spc_jump(0x0EB7);  return;
    case 0x0ECB:                                   /* BPL $0EB7 */
        if (!spc->n) { spc_at(4);  spc_jump(0x0EB7); }
        else         { spc_at(2);  spc_jump(0x0ECD); }
        return;
    case 0x0ECD:                                   /* CMP Y,!$00F4 */
        spc_at(3);
        cmp_y(spc_read8(0x00F4));
        spc_at(4);  spc_jump(0x0ED0);  return;
    case 0x0ED0:                                   /* BPL $0EB7 */
        if (!spc->n) { spc_at(4);  spc_jump(0x0EB7); }
        else         { spc_at(2);  spc_jump(0x0ED2); }
        return;
    default: return;
    }
}

/* MOV [d]+Y,A: the pointer lives in the direct page, Y indexes past it.
 * Everything this driver reaches that way is ordinary memory, so the write
 * needs no placing on a particular cycle. */
static void movs_idy(uint8_t ptr_off) {
    Spc *spc = spc_cpu();
    uint16_t at = (uint16_t)(read_dp16(ptr_off) + spc->y);
    spc_read8(at);
    spc_write8(at, spc->a);
}

/* ---- $2442: ask $118F whether this is a fresh tick. If it is not there is
 *      nothing to do; if it is, $1260 takes it from here. ---- */
static void spc_2442(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_at(t + 6);  spc_call(0x118F);                        t += 8;
    if (spc->z) {                                  /* BEQ $2448 */
        spc_at(t + 4 + 3);                         /* and JMP $1260 */
        spc_jump(0x1260);
        return;
    }
    spc_finish(t + 2 + 5);                         /* RET */
}

/* ---- $245A: the body the three entries below share. By the time it runs,
 *      $2A/$2B point at the voice's block, X holds its number, A and Y its
 *      two masks and $20 its step. The body writes those into the mixer's
 *      scratch at $04D6, $04D7 and $04DF, then looks at $04B0+X: zero means
 *      the voice has nothing to play, and the work goes to $12A0 by way of
 *      $24B1; anything else and the tick is handed to $1260, or dropped if
 *      $118F says it is not a fresh one. ---- */
static void body_245A(unsigned t) {
    Spc *spc = spc_cpu();
    spc_read8(0x04D6);  spc_write8(0x04D6, spc->a);          t += 5;
    spc->a = spc->y;  set_nz(spc->a);                        t += 2;
    spc_read8(0x04D7);  spc_write8(0x04D7, spc->a);          t += 5;
    spc->a = spc_read8(dp(0x20));  set_nz(spc->a);           t += 3;
    spc_read8(0x04DF);  spc_write8(0x04DF, spc->a);          t += 5;
    spc_read8(dp(0x2E));  spc_write8(dp(0x2E), spc->x);      t += 4;
    spc->a = spc_read8((uint16_t)(0x04B0 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc_read8(dp(0x2D));  spc_write8(dp(0x2D), spc->a);      t += 4;
    if (!spc->z) {                                 /* BEQ $247E not taken */
        t += 2;
        {   uint16_t at = (uint16_t)(0x04B4 + spc->x);
            spc_read8(at);  spc_write8(at, spc->a);  }       t += 6;
        spc_read8(dp(0x20));  spc_write8(dp(0x20), spc->a);  t += 4;
        spc->a = spc_read8(dp(0x2A));  set_nz(spc->a);       t += 3;
        spc->y = spc_read8(dp(0x2B));  set_nz(spc->y);       t += 3;
        spc_at(t + 6);  spc_call(0x24B1);                    t += 8;
        spc_at(t + 3);
        spc_jump(0x12A0);
        return;
    }
    t += 4;                                        /* BEQ $247E taken */
    spc->a = spc_read8((uint16_t)(0x04B4 + spc->x));
    set_nz(spc->a);                                          t += 5;
    cmp_a(0x00);                                             t += 2;
    if (spc->z) {                                  /* BNE $2486 not taken */
        spc_finish(t + 2 + 5);                     /* RET */
        return;
    }
    t += 4;
    spc_at(t + 6);  spc_call(0x118F);                        t += 8;
    if (!spc->z) {                                 /* BEQ $248C not taken */
        spc_finish(t + 2 + 5);                     /* RET */
        return;
    }
    spc_at(t + 4 + 3);                             /* and JMP $1260 */
    spc_jump(0x1260);
}

/* ---- $244B, $248F and $24A0: three ways in, one body. Each names its own
 *      voice and falls into $245A -- the first by walking into it, the two
 *      others by a branch that is always taken, since the MOV Y,#imm just
 *      above it leaves a value that is never zero. ---- */
static void spc_244B(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_read8(dp(0x2A));  spc_write8(dp(0x2A), 0x78);        t += 5;
    spc_read8(dp(0x2B));  spc_write8(dp(0x2B), 0x04);        t += 5;
    spc->x = 0x03;  set_nz(0x03);                            t += 2;
    spc->a = 0x7F;  set_nz(0x7F);                            t += 2;
    spc->y = 0x80;  set_nz(0x80);                            t += 2;
    spc_read8(dp(0x20));  spc_write8(dp(0x20), 0x0E);        t += 5;
    body_245A(t);
}

static void spc_248F(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_read8(dp(0x2A));  spc_write8(dp(0x2A), 0x68);        t += 5;
    spc_read8(dp(0x2B));  spc_write8(dp(0x2B), 0x04);        t += 5;
    spc->x = 0x01;  set_nz(0x01);                            t += 2;
    spc->a = 0xDF;  set_nz(0xDF);                            t += 2;
    spc->y = 0x20;  set_nz(0x20);                            t += 2;
    spc_read8(dp(0x20));  spc_write8(dp(0x20), 0x0A);        t += 5;
    if (spc->z) {                                  /* BNE $245A: Y is $20,
                                                    * so never */
        spc_at(t + 2);
        spc_jump(0x24A0);
        return;
    }
    t += 4;
    body_245A(t);
}

static void spc_24A0(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_read8(dp(0x2A));  spc_write8(dp(0x2A), 0x70);        t += 5;
    spc_read8(dp(0x2B));  spc_write8(dp(0x2B), 0x04);        t += 5;
    spc->x = 0x02;  set_nz(0x02);                            t += 2;
    spc->a = 0xBF;  set_nz(0xBF);                            t += 2;
    spc->y = 0x40;  set_nz(0x40);                            t += 2;
    spc_read8(dp(0x20));  spc_write8(dp(0x20), 0x0C);        t += 5;
    if (spc->z) {                                  /* BNE $245A: Y is $40,
                                                    * so never */
        spc_at(t + 2);
        spc_jump(0x24B1);
        return;
    }
    t += 4;
    body_245A(t);
}

/* ---- $24B1: build the voice's eight-byte message for the main processor
 *      at the word in $22. The step in $20 splits into a high nibble that
 *      picks a row of the tables from $254C up, and a low nibble that picks
 *      a column; $04AF carries the row it settled on. The last byte depends
 *      on that row: most rows send it straight through, $1E, $10 and $1B
 *      have their own answers. ---- */
static void spc_24B1(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_push8(spc->a);                                       t += 4;
    spc_push8(spc->x);                                       t += 4;
    spc_push8(spc->y);                                       t += 4;
    movw_out(0x22);                                          t += 5;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    spc_read8(0x04AF);  spc_write8(0x04AF, spc->a);          t += 5;
    spc->y = 0x02;  set_nz(0x02);                            t += 2;
    spc->a = spc_read8(dp(0x20));  set_nz(spc->a);           t += 3;
    for (int i = 0; i < 4; i++) { lsr_a();                   t += 2; }
    spc->x = spc->a;  set_nz(spc->x);                        t += 2;
    cmp_a(0x00);                                             t += 2;
    if (spc->z) {                                  /* BNE $24DB not taken */
        t += 2;
        spc->a = spc_read8(dp(0x20));  set_nz(spc->a);       t += 3;
        spc->c = false;                                      t += 2;
        adc_a(0x0F);                                         t += 2;
        spc->x = spc->a;  set_nz(spc->x);                     t += 2;
        spc_read8(0x04AF);  spc_write8(0x04AF, spc->a);      t += 5;
        cmp_a(0x0C);                                         t += 2;
        if (spc->z) {                              /* BNE $24DB not taken */
            t += 2;
            spc_at(t + 6);  spc_call(0x1244);                t += 8;
            spc_at(t + 6);  spc_call(0x1236);                t += 8;
        } else {
            t += 4;
        }
    } else {
        t += 4;
    }
    spc->x = (uint8_t)(spc->x - 1);  set_nz(spc->x);          t += 2;
    spc_read8(dp(0x28));  spc_write8(dp(0x28), spc->x);      t += 4;
    spc->a = spc_read8((uint16_t)(0x254C + spc->x));
    set_nz(spc->a);                                          t += 5;
    movs_idy(0x22);                                          t += 7;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc->a = spc_read8((uint16_t)(0x256A + spc->x));
    set_nz(spc->a);                                          t += 5;
    movs_idy(0x22);                                          t += 7;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc->a = spc_read8((uint16_t)(0x2588 + spc->x));
    set_nz(spc->a);                                          t += 5;
    movs_idy(0x22);                                          t += 7;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc->a = spc_read8((uint16_t)(0x25A6 + spc->x));
    set_nz(spc->a);                                          t += 5;
    spc_read8(dp(0x21));  spc_write8(dp(0x21), spc->a);      t += 4;
    spc->a = spc_read8(dp(0x20));  set_nz(spc->a);           t += 3;
    spc->a &= 0x0F;  set_nz(spc->a);                         t += 2;
    spc->x = spc->a;  set_nz(spc->x);                        t += 2;
    spc->x = (uint8_t)(spc->x - 1);  set_nz(spc->x);         t += 2;
    spc_read8(dp(0x29));  spc_write8(dp(0x29), spc->a);      t += 4;
    spc->a = spc->x;  set_nz(spc->a);                        t += 2;
    spc->c = false;                                          t += 2;
    adc_a(spc_read8(dp(0x21)));                              t += 3;
    spc->x = spc->a;  set_nz(spc->x);                        t += 2;
    spc->a = spc_read8((uint16_t)(0x25C4 + spc->x));
    set_nz(spc->a);                                          t += 5;
    movs_idy(0x22);                                          t += 7;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc->x = spc_read8(dp(0x28));  set_nz(spc->x);           t += 3;
    spc->a = spc_read8((uint16_t)(0x2687 + spc->x));
    set_nz(spc->a);                                          t += 5;
    movs_idy(0x22);                                          t += 7;
    cmp_x(0x0C);                                             t += 2;
    if (spc->z) {                                  /* BNE $251F not taken */
        t += 2;
        spc->a = spc_read8(dp(0x29));  set_nz(spc->a);       t += 3;
        cmp_a(0x07);                                         t += 2;
        if (spc->c) {                              /* BCC $251F not taken */
            t += 2;
            spc->a = 0x10;  set_nz(0x10);                    t += 2;
            spc->y = 0x02;  set_nz(0x02);                    t += 2;
            movs_idy(0x22);                                  t += 7;
        } else {
            t += 4;
        }
    } else {
        t += 4;
    }
    spc->y = 0x00;  set_nz(0x00);                            t += 2;
    spc->a = spc_read8(0x04AF);  set_nz(spc->a);             t += 4;
    if (!spc->z) {                                 /* BNE $2534 */
        t += 4;
        cmp_a(0x1E);                                         t += 2;
        if (spc->z) {                              /* BEQ $2544 */
            t += 4;
            spc->a = 0x30;  set_nz(0x30);                    t += 2;
            t += 4;                                /* BNE $2528, always */
        } else {
            t += 2;
            cmp_a(0x10);                                     t += 2;
            bool to48 = spc->z;
            if (to48) { t += 4; }
            else {
                t += 2;
                cmp_a(0x1B);                                 t += 2;
                if (spc->z) { t += 4;  to48 = true; }
                else {
                    t += 2;
                    spc->a = 0x19;  set_nz(0x19);            t += 2;
                    t += 4;                        /* BNE $2528, always */
                }
            }
            if (to48) {                            /* $2548 */
                spc->a = 0x30;  set_nz(0x30);                t += 2;
                t += 4;                            /* BNE $2528, always */
            }
        }
    } else {
        t += 2;
        spc->a = 0x32;  set_nz(0x32);                        t += 2;
    }
    movs_idy(0x22);                                          t += 7;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc->a = spc_read8((uint16_t)(0x26A5 + spc->x));
    set_nz(spc->a);                                          t += 5;
    movs_idy(0x22);                                          t += 7;
    spc->y = spc_pop8();                                     t += 4;
    spc->x = spc_pop8();                                     t += 4;
    spc->a = spc_pop8();                                     t += 4;
    spc_finish(t + 5);                             /* RET */
}

/* SET1 and CLR1 on a direct-page byte: read, change the one bit, write. */
static void bit_dp(uint8_t offset, int bit, bool set) {
    uint16_t at = dp(offset);
    uint8_t v = spc_read8(at);
    v = set ? (uint8_t)(v | (1u << bit)) : (uint8_t)(v & ~(1u << bit));
    spc_write8(at, v);
}

/* ---- $1252: the third of a family with $1236 and $1244 -- the same six
 *      instructions on bit 7 instead of 5 or 6, and $04B7 instead of $04B5
 *      or $04B6. One per voice of the three the tick loop asks about. ---- */
static void spc_1252(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    bit_dp(0x1A, 7, false);                                  t += 4;
    bit_dp(0x46, 7, true);                                   t += 4;
    bit_dp(0x47, 7, true);                                   t += 4;
    bit_dp(0x5E, 7, true);                                   t += 4;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    spc_read8(0x04B7);  spc_write8(0x04B7, spc->a);          t += 5;
    spc_finish(t + 5);                             /* RET */
}

/* ---- $1260: the voice is stopping. $04D6 masks its bit out of $1A and
 *      $04D7 puts it back into the three key-on words at $46, $47 and $5E;
 *      then its two table rows are copied into the pattern at $0321 and
 *      $0351, $0C44 and $093E are told, and its two slots at $04B4 and
 *      $04C8 are cleared. ---- */
static void spc_1260(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = spc_read8(0x04DF);  set_nz(spc->a);             t += 4;
    spc->x = spc->a;  set_nz(spc->x);                        t += 2;
    spc->a = spc_read8(dp(0x1A));  set_nz(spc->a);           t += 3;
    spc->a &= spc_read8(0x04D6);  set_nz(spc->a);            t += 4;
    spc_read8(dp(0x1A));  spc_write8(dp(0x1A), spc->a);      t += 4;
    {   static const uint8_t keyon[] = { 0x46, 0x47, 0x5E };
        for (int i = 0; i < 3; i++) {
            spc->a = spc_read8(dp(keyon[i]));  set_nz(spc->a);        t += 3;
            spc->a |= spc_read8(0x04D7);  set_nz(spc->a);             t += 4;
            spc_read8(dp(keyon[i]));
            spc_write8(dp(keyon[i]), spc->a);                         t += 4;
        }   }
    spc->a = spc_read8((uint16_t)(0x04E0 + spc->x));  set_nz(spc->a); t += 5;
    {   uint16_t at = (uint16_t)(0x0321 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }                    t += 6;
    spc->a = spc_read8((uint16_t)(0x04F0 + spc->x));  set_nz(spc->a); t += 5;
    {   uint16_t at = (uint16_t)(0x0351 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }                    t += 6;
    spc_at(t + 6);  spc_call(0x0C44);                        t += 8;
    spc->a = spc_read8((uint16_t)(0x0211 + spc->x));  set_nz(spc->a); t += 5;
    spc_at(t + 6);  spc_call(0x093E);                        t += 8;
    spc->x = spc_read8(dp(0x2E));  set_nz(spc->x);           t += 3;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    {   uint16_t at = (uint16_t)(0x04B4 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }                    t += 6;
    {   uint16_t at = (uint16_t)(0x04C8 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }                    t += 6;
    spc_finish(t + 5);                             /* RET */
}

/* ---- $12BF-$1300: the tail three entries share. $1301 takes the first two
 *      bytes of the message at $22, then seven more are copied from [$22] to
 *      the voice's own block at [$20], the voice's bit goes back into $1A
 *      and $46, and nine slots spread across the page are cleared before
 *      $04B4+X is set from $2D. ---- */
static void body_12BF(unsigned t) {
    Spc *spc = spc_cpu();
    spc_at(t + 6);  spc_call(0x1301);                        t += 8;
    spc_write8(dp(0x20), spc_read8(dp(0x2A)));     /* MOV $20,$2A -- no read
                                                    * of the destination */  t += 5;
    spc_write8(dp(0x21), spc_read8(dp(0x2B)));                            t += 5;
    spc->y = 0x00;  set_nz(0x00);                            t += 2;
    for (;;) {                                     /* seven bytes across */
        spc->a = spc_read8((uint16_t)(read_dp16(0x22) + spc->y));
        set_nz(spc->a);                                      t += 6;
        movs_idy(0x20);                                      t += 7;
        spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);     t += 2;
        cmp_y(0x07);                                         t += 2;
        if (!spc->z) { t += 4; continue; }          /* BNE $12CA */
        t += 2;
        break;
    }
    spc->a = spc_read8(dp(0x1A));  set_nz(spc->a);           t += 3;
    spc->a |= spc_read8(0x04D7);  set_nz(spc->a);            t += 4;
    spc_read8(dp(0x1A));  spc_write8(dp(0x1A), spc->a);      t += 4;
    spc->a = spc_read8(dp(0x46));  set_nz(spc->a);           t += 3;
    spc->a |= spc_read8(0x04D7);  set_nz(spc->a);            t += 4;
    spc_read8(dp(0x46));  spc_write8(dp(0x46), spc->a);      t += 4;
    spc->a = spc_read8(0x04D7);  set_nz(spc->a);   /* read and thrown away,
                                                    * but the chip pays */  t += 4;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    {   uint16_t at = (uint16_t)(0x04B8 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }                    t += 6;
    {   static const uint8_t dpx[] = { 0xD0, 0xD4, 0xD8 };
        for (int i = 0; i < 3; i++) {
            uint16_t at = dp((uint8_t)(dpx[i] + spc->x));
            spc_read8(at);  spc_write8(at, spc->a);                   t += 5;
        }   }
    {   static const uint16_t abx[] = { 0x049C, 0x04B0, 0x0450, 0x0454 };
        for (int i = 0; i < 4; i++) {
            uint16_t at = (uint16_t)(abx[i] + spc->x);
            spc_read8(at);  spc_write8(at, spc->a);                   t += 6;
        }   }
    spc->a = spc_read8(dp(0x2D));  set_nz(spc->a);           t += 3;
    {   uint16_t at = (uint16_t)(0x04B4 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }                    t += 6;
    spc_finish(t + 5);                             /* RET */
}

/* $12BA and $12BC: pick the voice up again and clear $04CC+X. */
static void path_12BA(unsigned t) {
    Spc *spc = spc_cpu();
    spc->x = spc_read8(dp(0x2E));  set_nz(spc->x);           t += 3;
    {   uint16_t at = (uint16_t)(0x04CC + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }                    t += 6;
    body_12BF(t);
}

/* ---- $12A0: the voice has a message waiting. Its address arrives in YA
 *      and is put down at $22; $04CC+X and $04C8+X are cleared, and the
 *      shared tail does the rest. ---- */
static void spc_12A0(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    movw_out(0x22);                                          t += 5;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    spc->x = spc_read8(dp(0x2E));  set_nz(spc->x);           t += 3;
    {   uint16_t at = (uint16_t)(0x04CC + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }                    t += 6;
    {   uint16_t at = (uint16_t)(0x04C8 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }                    t += 6;
    body_12BF(t + 3);                              /* JMP $12BF */
}

/* ---- $12AF: the same, but the voice's number is kept at $48 first, and a
 *      zero there means the message is taken as empty. ---- */
static void spc_12AF(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    movw_out(0x22);                                          t += 5;
    spc->a = spc->x;  set_nz(spc->a);                        t += 2;
    spc_read8(dp(0x48));  spc_write8(dp(0x48), spc->a);      t += 4;
    if (!spc->z) {                                 /* BNE $12BA */
        path_12BA(t + 4);
        return;
    }
    t += 2;
    spc_at(t);
    spc_jump(0x12B6);
}

/* ---- $12B6: the plain way in -- the address in YA, nothing else. ---- */
static void spc_12B6(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    movw_out(0x22);                                          t += 5;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    path_12BA(t);
}

/* ---- $19C5: a table entry that does nothing but come back. Several of the
 *      driver's jump tables point here for a step with no work. ---- */
static void spc_19C5(void) {
    spc_finish(5);                                 /* RET */
}

/* ---- $19C6: stop voice 7. Two kinds of step, $29 and $21, are left alone;
 *      anything else has $074F run twice over $70 and $71, bit 7 cleared in
 *      $1A and set in the three key-on words, and $04B7 cleared.
 *
 *      Reached through the table at $14C8, not by a call, which is why it
 *      shows up in no scenario's list of call targets. ---- */
static void spc_19C6(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = spc_read8(0x04B7);  set_nz(spc->a);             t += 4;
    cmp_a(0x29);                                             t += 2;
    if (spc->z) { spc_finish(t + 4 + 5); return; }  /* BEQ $19C5 -> RET */
    t += 2;
    cmp_a(0x21);                                             t += 2;
    if (spc->z) { spc_finish(t + 4 + 5); return; }  /* BEQ $19C5 -> RET */
    t += 2;
    spc->a = 0x01;  set_nz(0x01);                            t += 2;
    spc->y = 0x70;  set_nz(0x70);                            t += 2;
    spc_at(t + 6);  spc_call(0x074F);                        t += 8;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc_at(t + 6);  spc_call(0x074F);                        t += 8;
    bit_dp(0x1A, 7, false);                                  t += 4;
    bit_dp(0x46, 7, true);                                   t += 4;
    bit_dp(0x47, 7, true);                                   t += 4;
    bit_dp(0x5E, 7, true);                                   t += 4;
    spc->x = spc_read8(dp(0x2E));  set_nz(spc->x);           t += 3;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    spc_read8(0x04B7);  spc_write8(0x04B7, spc->a);          t += 5;
    spc_finish(t + 5);                             /* RET */
}

/* ---- $19EC: the twin of $2442 -- ask $118F whether the tick is fresh, and
 *      hand over to $1260 if it is. Reached through the tables around
 *      $16B2. ---- */
static void spc_19EC(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_at(t + 6);  spc_call(0x118F);                        t += 8;
    if (spc->z) {                                  /* BEQ $19F2 */
        spc_at(t + 4 + 3);                         /* and JMP $1260 */
        spc_jump(0x1260);
        return;
    }
    spc_finish(t + 2 + 5);                         /* RET */
}


/* ---- Ninety-seven entries of one shape, scattered across $17xx to $24xx:
 *
 *          MOV A,#lo
 *          MOV Y,#hi
 *          JMP $12A0
 *
 *      a pointer to a message, handed to $12A0 to be passed on. The driver's
 *      jump tables are full of them -- one per sound the game can ask for --
 *      and nearly all of them point at the seven bytes that follow the entry
 *      itself, though $18CA and $240A point into the scratch at $04D8 and
 *      three entries share a message.
 *
 *      One routine serves all of them. The two immediates are read from the
 *      chip's memory the way the chip reads them, so the entry's own address
 *      is all that tells them apart, and the list below is only there to say
 *      where they are. It was found by looking for the pattern rather than
 *      by reading the tables: a match can only ever run if the chip jumps to
 *      it, and if it does, these three instructions are what is there. ---- */
static void spc_msg_to_12A0(void) {
    Spc *spc = spc_cpu();
    uint16_t at = spc->pc;
    spc->a = spc_read8((uint16_t)(at + 1));  set_nz(spc->a);
    spc->y = spc_read8((uint16_t)(at + 3));  set_nz(spc->y);
    spc_at(2 + 2 + 3);
    spc_jump(0x12A0);
}

/* ---- $1236 and $1244: the other two of the family $1252 belongs to. Bit 5
 *      with $04B5, bit 6 with $04B6, bit 7 with $04B7 -- one per voice. ---- */
static void clear_voice(int bit, uint16_t slot) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    bit_dp(0x1A, bit, false);                                t += 4;
    bit_dp(0x46, bit, true);                                 t += 4;
    bit_dp(0x47, bit, true);                                 t += 4;
    bit_dp(0x5E, bit, true);                                 t += 4;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    spc_read8(slot);  spc_write8(slot, spc->a);              t += 5;
    spc_finish(t + 5);                             /* RET */
}
static void spc_1236(void) { clear_voice(5, 0x04B5); }
static void spc_1244(void) { clear_voice(6, 0x04B6); }

/* ---- $0C91: one instruction in front of $0C94, which is translated
 *      already -- it folds $47 into $5E before the pointers are laid down.
 *      Reached on its own, so it needs its own entry. ---- */
static void spc_0C91(void) {
    Spc *spc = spc_cpu();
    uint8_t v = (uint8_t)(spc_read8(dp(0x5E)) | spc_read8(dp(0x47)));
    spc_write8(dp(0x5E), v);
    set_nz(v);
    spc_at(6);
    spc_jump(0x0C94);
}

/* ---- $0ED2-$0EEA: the head and the tail of the upload. Ports 2 and 3 hold
 *      the address the bytes are to go to, which is put down at $14 for the
 *      loop at $0EB2 to index; then port 0 is read and answered, and if the
 *      main processor has something to send the loop takes over. When it has
 *      not, $31 goes to $00F1 -- the chip's own control register, which is
 *      why this one is placed as carefully as the ports.
 *
 *      Same shape as the loop it belongs to: an entry an instruction, each
 *      port on the cycle spc.c touches it. ---- */
static void spc_0ED2_upload(void) {
    Spc *spc = spc_cpu();
    switch (spc->pc) {
    case 0x0ED2:                                   /* MOV A,!$00F6 */
        spc_at(3);
        spc->a = spc_read8(0x00F6);  set_nz(spc->a);
        spc_at(4);  spc_jump(0x0ED5);  return;
    case 0x0ED5:                                   /* MOV Y,!$00F7 */
        spc_at(3);
        spc->y = spc_read8(0x00F7);  set_nz(spc->y);
        spc_at(4);  spc_jump(0x0ED8);  return;
    case 0x0ED8:                                   /* MOVW $14,YA */
        movw_out(0x14);
        spc_at(5);  spc_jump(0x0EDA);  return;
    case 0x0EDA:                                   /* MOV Y,!$00F4 */
        spc_at(3);
        spc->y = spc_read8(0x00F4);  set_nz(spc->y);
        spc_at(4);  spc_jump(0x0EDD);  return;
    case 0x0EDD:                                   /* MOV A,!$00F5 */
        spc_at(3);
        spc->a = spc_read8(0x00F5);  set_nz(spc->a);
        spc_at(4);  spc_jump(0x0EE0);  return;
    case 0x0EE0:                                   /* MOV !$00F4,Y */
        store_abs(0x00F4, spc->y);
        spc_at(5);  spc_jump(0x0EE3);  return;
    case 0x0EE3:                                   /* BNE $0EB2 */
        if (!spc->z) { spc_at(4);  spc_jump(0x0EB2); }
        else         { spc_at(2);  spc_jump(0x0EE5); }
        return;
    case 0x0EE5:                                   /* MOV X,#$31 */
        spc->x = 0x31;  set_nz(0x31);
        spc_at(2);  spc_jump(0x0EE7);  return;
    case 0x0EE7:                                   /* MOV !$00F1,X -- the
                                                    * control register */
        store_abs(0x00F1, spc->x);
        spc_at(5);  spc_jump(0x0EEA);  return;
    case 0x0EEA:
        spc_finish(5);                             /* RET */
        return;
    default: return;
    }
}

/* ---- $0EEB and $0EFA: overwrite a message in the mixer's scratch from the
 *      word that arrives in YA -- seven bytes to $04D8, or three to $04DA.
 *      The same eight instructions both times. ---- */
static void copy_msg(uint16_t dst, uint8_t count) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    movw_out(0x20);                                          t += 5;
    spc->y = 0x00;  set_nz(0x00);                            t += 2;
    for (;;) {
        spc->a = spc_read8((uint16_t)(read_dp16(0x20) + spc->y));
        set_nz(spc->a);                                      t += 6;
        {   uint16_t at = (uint16_t)(dst + spc->y);
            spc_read8(at);  spc_write8(at, spc->a);  }       t += 6;
        spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);     t += 2;
        cmp_y(count);                                        t += 2;
        if (!spc->z) { t += 4; continue; }
        t += 2;
        break;
    }
    spc_finish(t + 5);                             /* RET */
}
static void spc_0EEB(void) { copy_msg(0x04D8, 0x07); }
static void spc_0EFA(void) { copy_msg(0x04DA, 0x03); }

/* ---- $1D8D and $1DE4: ask $118F whether the tick is fresh and come back
 *      either way. The answer is left in the flags for whoever called. ---- */
static void spc_ask_118F(void) {
    unsigned t = 0;
    spc_at(t + 6);  spc_call(0x118F);                        t += 8;
    spc_finish(t + 5);                             /* RET */
}

/* ---- $0A4D: take the note in A. $0931 turns it into a pitch, which is
 *      kept at $0320+X and then subtracted from $0301+X; $0B85 scales what
 *      is left, and the two bytes of that go to $0310+X and $0311+X. The
 *      note itself was put at $90+X on the way in, and pushed so X can be
 *      borrowed for the first call. ---- */
static void spc_0A4D(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    {   uint16_t at = dp((uint8_t)(0x90 + spc->x));
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 5;
    spc_push8(spc->a);                                       t += 4;
    spc_at(t + 6);  spc_call(0x0931);                        t += 8;
    {   uint16_t at = (uint16_t)(0x0320 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc->c = true;                                           t += 2;
    sbc_a(spc_read8((uint16_t)(0x0301 + spc->x)));           t += 5;
    spc->x = spc_pop8();                           /* POP sets no flags */ t += 4;
    spc_at(t + 6);  spc_call(0x0B85);                        t += 8;
    {   uint16_t at = (uint16_t)(0x0310 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc->a = spc->y;  set_nz(spc->a);                        t += 2;
    {   uint16_t at = (uint16_t)(0x0311 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc_finish(t + 5);                             /* RET */
}

/* ---- $0A66: put A away at $0381+X and come back. ---- */
static void spc_0A66(void) {
    Spc *spc = spc_cpu();
    uint16_t at = (uint16_t)(0x0381 + spc->x);
    spc_read8(at);  spc_write8(at, spc->a);
    spc_finish(6 + 5);                             /* and RET */
}

/* MOV A,[d]+Y: read through a direct-page pointer, Y past it. */
static uint8_t read_idy(uint8_t ptr_off) {
    Spc *spc = spc_cpu();
    uint8_t v = spc_read8((uint16_t)(read_dp16(ptr_off) + spc->y));
    set_nz(v);
    return v;
}

/* ---- $0F42: split the command byte at $22 into its two halves. The high
 *      one indexes the table at $1005 and the low one, less one, the table
 *      at $100D; the two answers go to $04D8 and $04D9 for the mixer. ---- */
static void spc_0F42(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = spc_read8(dp(0x22));  set_nz(spc->a);           t += 3;
    for (int i = 0; i < 4; i++) { lsr_a();                   t += 2; }
    spc->y = spc->a;  set_nz(spc->y);                        t += 2;
    spc->a = spc_read8((uint16_t)(0x1005 + spc->y));  set_nz(spc->a); t += 5;
    spc_read8(0x04D8);  spc_write8(0x04D8, spc->a);          t += 5;
    spc->a = spc_read8(dp(0x22));  set_nz(spc->a);           t += 3;
    spc->a &= 0x0F;  set_nz(spc->a);                         t += 2;
    spc->a = (uint8_t)(spc->a - 1);  set_nz(spc->a);         t += 2;
    spc->y = spc->a;  set_nz(spc->y);                        t += 2;
    spc->a = spc_read8((uint16_t)(0x100D + spc->y));  set_nz(spc->a); t += 5;
    spc_read8(0x04D9);  spc_write8(0x04D9, spc->a);          t += 5;
    spc_finish(t + 5);                             /* RET */
}

/* ---- $0F09: start a voice on a command stream. The stream's address is
 *      kept at $0480+X so the reader below can find it again, the third and
 *      fourth bytes are taken as the first command, and $12B6 is left to
 *      send the message at $04D8. ---- */
static void spc_0F09(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_at(t + 6);  spc_call(0x0EFA);                        t += 8;
    spc->x = spc_read8(dp(0x2F));  set_nz(spc->x);           t += 3;
    spc->a = spc_read8(dp(0x20));  set_nz(spc->a);           t += 3;
    {   uint16_t at = (uint16_t)(0x0480 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc->a = spc_read8(dp(0x21));  set_nz(spc->a);           t += 3;
    spc->x = (uint8_t)(spc->x + 1);  set_nz(spc->x);         t += 2;
    {   uint16_t at = (uint16_t)(0x0480 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    spc_read8(0x04DE);  spc_write8(0x04DE, spc->a);          t += 5;
    spc->x = spc_read8(dp(0x2E));  set_nz(spc->x);           t += 3;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    {   uint16_t at = (uint16_t)(0x04C8 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc->y = 0x03;  set_nz(0x03);                            t += 2;
    spc->a = read_idy(0x20);                                 t += 6;
    spc_read8(dp(0x22));  spc_write8(dp(0x22), spc->a);      t += 4;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc->a = read_idy(0x20);                                 t += 6;
    spc_read8(0x04DD);  spc_write8(0x04DD, spc->a);          t += 5;
    cmp_a(0xC9);                                             t += 2;
    if (spc->z) {                                  /* BNE $0F38 not taken */
        t += 2;
        uint16_t at = (uint16_t)(0x04C8 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);              t += 6;
    } else {
        t += 4;
    }
    spc_at(t + 6);  spc_call(0x0F42);                        t += 8;
    spc->a = 0xD8;  set_nz(0xD8);                            t += 2;
    spc->y = 0x04;  set_nz(0x04);                            t += 2;
    spc_at(t + 3);
    spc_jump(0x12B6);
}

/* ---- $0F5C: the command reader, and the busiest thing left in the driver.
 *
 *      $D0+X is how far into the stream this voice has read. Each turn takes
 *      the byte there (five on from the start) and acts on it: zero ends the
 *      stream, anything without bit 7 is a note and goes through $0F42, and
 *      four values are commands of their own -- $E0 a jump to $108F, $E1 and
 *      $ED two ways of walking the list at $0463/$0464 through $101C, and
 *      $C9 a stop.
 *
 *      Written with the jumps the chip makes, because the shape is a jump
 *      table and reads straighter that way than nested loops would. ---- */
static void spc_0F5C(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_at(t + 6);  spc_call(0x118F);                        t += 8;
    if (!spc->z) {                                 /* BEQ $0F62 not taken */
        spc_finish(t + 2 + 5);                     /* RET */
        return;
    }
    t += 4;
    spc->a = spc_read8(dp(0x2A));  set_nz(spc->a);           t += 3;
    spc->a = (uint8_t)(spc->a + 1);  set_nz(spc->a);         t += 2;
    spc->a = (uint8_t)(spc->a + 1);  set_nz(spc->a);         t += 2;
    spc->y = spc_read8(dp(0x2B));  set_nz(spc->y);           t += 3;
    spc_at(t + 6);  spc_call(0x0EFA);                        t += 8;

head_0F6B:
    spc->a = spc_read8(dp((uint8_t)(0xD0 + spc->x)));
    set_nz(spc->a);                                          t += 4;
    spc->c = false;                                          t += 2;
    adc_a(0x05);                                             t += 2;
    spc->y = spc->a;  set_nz(spc->y);                        t += 2;
    {   uint16_t at = dp((uint8_t)(0xD0 + spc->x));
        uint8_t v = (uint8_t)(spc_read8(at) + 1);
        spc_write8(at, v);  set_nz(v);  }                    t += 5;
    spc->x = spc_read8(dp(0x2F));  set_nz(spc->x);           t += 3;
    spc->a = spc_read8((uint16_t)(0x0480 + spc->x));  set_nz(spc->a); t += 5;
    spc_read8(dp(0x20));  spc_write8(dp(0x20), spc->a);      t += 4;
    spc->x = (uint8_t)(spc->x + 1);  set_nz(spc->x);         t += 2;
    spc->a = spc_read8((uint16_t)(0x0480 + spc->x));  set_nz(spc->a); t += 5;
    spc_read8(dp(0x21));  spc_write8(dp(0x21), spc->a);      t += 4;
    spc->a = read_idy(0x20);                                 t += 6;
    spc_read8(dp(0x22));  spc_write8(dp(0x22), spc->a);      t += 4;
    if (spc->z) {                                  /* BEQ $0FA8 */
        spc_at(t + 4 + 3);                         /* and JMP $1260 */
        spc_jump(0x1260);
        return;
    }
    t += 2;
    spc->x = spc_read8(dp(0x2E));  set_nz(spc->x);           t += 3;
    spc->a &= 0x80;  set_nz(spc->a);                         t += 2;
    if (spc->z) goto at_0FAB;                      /* BEQ $0FAB */
    t += 2;
    spc->a = spc_read8(dp(0x22));  set_nz(spc->a);           t += 3;
    cmp_a(0xE0);                                             t += 2;
    if (spc->z) { t += 4;  goto at_0FBD; }
    t += 2;
    cmp_a(0xC9);                                             t += 2;
    if (spc->z) { t += 4;  goto at_1001; }
    t += 2;
    cmp_a(0xE1);                                             t += 2;
    if (spc->z) { t += 4;  goto at_0FC9; }
    t += 2;
    cmp_a(0xED);                                             t += 2;
    if (spc->z) { t += 4;  goto at_0FF5; }
    t += 2;
    spc->y = spc_read8(dp(0x22));  set_nz(spc->y);           t += 3;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    {   uint16_t at = (uint16_t)(0x04C8 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc_at(t + 3);
    spc_jump(0x1046);
    return;

at_0FAB:                                           /* a note */
    t += 4;
    spc_at(t + 6);  spc_call(0x0F42);                        t += 8;
    spc->a = spc_read8(0x04D8);  set_nz(spc->a);             t += 4;
    {   uint16_t at = (uint16_t)(0x04BC + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc->a = spc_read8(0x04D9);  set_nz(spc->a);             t += 4;
    {   uint16_t at = (uint16_t)(0x04C0 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    t += 3;                                        /* JMP $0F6B */
    goto head_0F6B;

at_0FBD:                                           /* $E0 */
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc->a = read_idy(0x20);                                 t += 6;
    spc_at(t + 6);  spc_call(0x108F);                        t += 8;
    spc->x = spc_read8(dp(0x2E));  set_nz(spc->x);           t += 3;

at_0FC5:
    {   uint16_t at = dp((uint8_t)(0xD0 + spc->x));
        uint8_t v = (uint8_t)(spc_read8(at) + 1);
        spc_write8(at, v);  set_nz(v);  }                    t += 5;
    if (!spc->z) { t += 4;  goto head_0F6B; }      /* BNE $0F6B */
    t += 2;

at_0FC9:                                           /* $E1 */
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc->a = read_idy(0x20);                                 t += 6;
    spc_read8(dp(0x23));  spc_write8(dp(0x23), spc->a);      t += 4;
    spc->a = spc_read8(0x04DB);  set_nz(spc->a);             t += 4;
    spc_read8(dp(0x22));  spc_write8(dp(0x22), spc->a);      t += 4;

at_0FD3:
    spc->a = spc_read8(0x04DF);  set_nz(spc->a);             t += 4;
    spc->x = spc->a;  set_nz(spc->x);                        t += 2;
    spc_at(t + 6);  spc_call(0x101C);                        t += 8;
    spc->y = spc_read8(dp(0x2E));  set_nz(spc->y);           t += 3;
    spc->a = 0x08;  set_nz(0x08);                            t += 2;
    mul_ya();                                                t += 9;
    spc->x = spc->a;  set_nz(spc->x);                        t += 2;
    spc->a = spc_read8(dp(0x23));  set_nz(spc->a);           t += 3;
    {   uint16_t at = (uint16_t)(0x0464 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc_read8(0x04DC);  spc_write8(0x04DC, spc->a);          t += 5;
    spc->a = spc_read8(dp(0x22));  set_nz(spc->a);           t += 3;
    {   uint16_t at = (uint16_t)(0x0463 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc_read8(0x04DB);  spc_write8(0x04DB, spc->a);          t += 5;
    spc->x = spc_read8(dp(0x2E));  set_nz(spc->x);           t += 3;
    t += 3;                                        /* JMP $0FC5 */
    goto at_0FC5;

at_0FF5:                                           /* $ED */
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc->a = read_idy(0x20);                                 t += 6;
    spc_read8(dp(0x22));  spc_write8(dp(0x22), spc->a);      t += 4;
    spc->a = spc_read8(0x04DC);  set_nz(spc->a);             t += 4;
    spc_read8(dp(0x23));  spc_write8(dp(0x23), spc->a);      t += 4;
    if (!spc->z) { t += 4;  goto at_0FD3; }        /* BNE $0FD3 */
    t += 2;

at_1001:                                           /* $C9, and the way out */
    {   uint16_t at = (uint16_t)(0x04C8 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc_finish(t + 5);                             /* RET */
}

/* ---- $0A6A: lay a note's two bytes into $0240/$0241 through $0931, keep
 *      the old pair from $30/$31 at $0230/$0231, and walk into $0A82, which
 *      puts the new pair back. A jump-table entry; the table word is at
 *      $0BBF. ---- */
static void spc_0A6A(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    {   uint16_t at = (uint16_t)(0x0240 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc_at(t + 6);  spc_call(0x0931);                        t += 8;
    {   uint16_t at = (uint16_t)(0x0241 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc_at(t + 6);  spc_call(0x0931);                        t += 8;
    {   uint16_t at = dp((uint8_t)(0x80 + spc->x));
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 5;
    spc->a = spc_read8(dp((uint8_t)(0x30 + spc->x)));
    set_nz(spc->a);                                          t += 4;
    {   uint16_t at = (uint16_t)(0x0230 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc->a = spc_read8(dp((uint8_t)(0x31 + spc->x)));
    set_nz(spc->a);                                          t += 4;
    {   uint16_t at = (uint16_t)(0x0231 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc_at(t);
    spc_jump(0x0A82);                              /* walks straight in */
}

/* ---- $101C: the voice is being taken over. Its pitch goes to $0321+X and
 *      $C0 -- silence -- to $0351+X, $11 takes the value of $23, $10 is
 *      cleared, the voice's bit leaves $47, and $0C53 finishes it. ---- */
static void spc_101C(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = spc_read8(dp(0x22));  set_nz(spc->a);           t += 3;
    {   uint16_t at = (uint16_t)(0x0321 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc->a = 0xC0;  set_nz(0xC0);                            t += 2;
    {   uint16_t at = (uint16_t)(0x0351 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc_write8(dp(0x11), spc_read8(dp(0x23)));     /* MOV $11,$23 */       t += 5;
    spc_read8(dp(0x10));  spc_write8(dp(0x10), 0x00);  /* MOV $10,#$00 */  t += 5;
    spc->a = spc_read8(dp(0x47));  set_nz(spc->a);           t += 3;
    spc->a &= spc_read8(0x04D6);  set_nz(spc->a);            t += 4;
    spc_read8(dp(0x47));  spc_write8(dp(0x47), spc->a);      t += 4;
    spc_at(t + 3);
    spc_jump(0x0C53);
}

/* ---- $1036 and $1038: start a voice. $45 is marked, $47 cleared, and
 *      $06DA called with the word at $10 and $0E in X.
 *
 *      Two entries. $1038 is the one that is actually used -- $22ED and the
 *      jump tables call it with the word already in YA -- and $1036 is the
 *      same thing with a zero A put in first. The chip enters at $1038 and
 *      never walks through $1036, which is how this came to light: $1036
 *      was registered and the count of what the chip still ran itself did
 *      not move. ---- */
static void body_1038(unsigned t) {
    Spc *spc = spc_cpu();
    spc_push8(spc->x);                                       t += 4;
    bit_dp(0x45, 7, true);                                   t += 4;
    bit_dp(0x47, 7, false);                                  t += 4;
    spc->x = 0x0E;  set_nz(0x0E);                            t += 2;
    movw_out(0x10);                                          t += 5;
    spc_at(t + 6);  spc_call(0x06DA);                        t += 8;
    spc->x = spc_pop8();                           /* POP sets no flags */ t += 4;
    spc_finish(t + 5);                             /* RET */
}

static void spc_1036(void) {
    Spc *spc = spc_cpu();
    spc->a = 0x00;  set_nz(0x00);
    body_1038(2);
}

static void spc_1038(void) { body_1038(0); }

/* ---- $1046: the same hand-off as $1036 but for a voice that is already
 *      playing -- A is kept across, and X comes from $04DF. ---- */
static void spc_1046(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_push8(spc->x);                                       t += 4;
    spc_push8(spc->a);                                       t += 4;
    spc->a = spc_read8(dp(0x47));  set_nz(spc->a);           t += 3;
    spc->a &= spc_read8(0x04D6);  set_nz(spc->a);            t += 4;
    spc_read8(dp(0x47));  spc_write8(dp(0x47), spc->a);      t += 4;
    spc->a = spc_read8(0x04DF);  set_nz(spc->a);             t += 4;
    spc->x = spc->a;  set_nz(spc->x);                        t += 2;
    spc->a = spc_pop8();                                     t += 4;
    movw_out(0x10);                                          t += 5;
    spc_at(t + 6);  spc_call(0x06DA);                        t += 8;
    spc->x = spc_pop8();                                     t += 4;
    spc_finish(t + 5);                             /* RET */
}

/* ---- $105B: remember a stream's address at $0458 and mark the voice as
 *      having one at $0454. ---- */
static void spc_105B(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->x = spc_read8(dp(0x2F));  set_nz(spc->x);           t += 3;
    {   uint16_t at = (uint16_t)(0x0458 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc->a = spc->y;  set_nz(spc->a);                        t += 2;
    {   uint16_t at = (uint16_t)(0x0459 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc->x = spc_read8(dp(0x2E));  set_nz(spc->x);           t += 3;
    spc->a = 0x01;  set_nz(0x01);                            t += 2;
    {   uint16_t at = (uint16_t)(0x0454 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc_finish(t + 5);                             /* RET */
}

/* ---- $106C: run $074F twice over two neighbouring steps, five on from
 *      $04D5. The second call is a jump, so its RET is this routine's. ---- */
static void spc_106C(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_push8(spc->y);                                       t += 4;
    spc_push8(spc->a);                                       t += 4;
    spc->a = spc_read8(0x04D5);  set_nz(spc->a);             t += 4;
    spc->c = false;                                          t += 2;
    adc_a(0x05);                                             t += 2;
    spc->y = spc->a;  set_nz(spc->y);                        t += 2;
    spc_read8(dp(0x20));  spc_write8(dp(0x20), spc->a);      t += 4;
    spc->a = spc_pop8();                                     t += 4;
    spc_at(t + 6);  spc_call(0x074F);                        t += 8;
    spc->y = spc_pop8();                                     t += 4;
    spc->a = spc->y;  set_nz(spc->a);                        t += 2;
    spc->y = spc_read8(dp(0x20));  set_nz(spc->y);           t += 3;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc_at(t + 3);
    spc_jump(0x074F);
}

/* ---- $11FE and $1211: clear the voice slots. $1211 does the eight at
 *      $04B0 and $04B4, and $11FE calls it and then clears five more --
 *      with A still zero from the call, which is why it reads as a row of
 *      stores with nothing in between. ---- */
static void spc_1211(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    {   static const uint16_t slots[] = { 0x04B4, 0x04B5, 0x04B6, 0x04B7,
                                          0x04B0, 0x04B1, 0x04B2, 0x04B3 };
        for (unsigned i = 0; i < sizeof slots / sizeof *slots; i++) {
            spc_read8(slots[i]);  spc_write8(slots[i], spc->a);  t += 5;
        }   }
    spc_finish(t + 5);                             /* RET */
}

static void spc_11FE(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_at(t + 6);  spc_call(0x1211);                        t += 8;
    {   static const uint16_t slots[] = { 0x0491, 0x04C8, 0x04C9, 0x04CA, 0x04CB };
        for (unsigned i = 0; i < sizeof slots / sizeof *slots; i++) {
            spc_read8(slots[i]);  spc_write8(slots[i], spc->a);  t += 5;
        }   }
    spc_finish(t + 5);                             /* RET */
}

/* ---- $22ED: walk the pair list at $230D. $D0+X says how far this voice has
 *      read; a zero first byte ends the list and hands the tick to $1260,
 *      otherwise the two bytes go to $1038 as a word and the position moves
 *      on by two. ---- */
static void spc_22ED(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_at(t + 6);  spc_call(0x118F);                        t += 8;
    if (!spc->z) {                                 /* BNE $230C -> RET */
        spc_finish(t + 4 + 5);
        return;
    }
    t += 2;
    spc->y = spc_read8(dp((uint8_t)(0xD0 + spc->x)));
    set_nz(spc->y);                                          t += 4;
    spc->a = spc_read8((uint16_t)(0x230D + spc->y));
    set_nz(spc->a);                                          t += 5;
    cmp_a(0x00);                                             t += 2;
    if (spc->z) {                                  /* BNE $22FE not taken */
        spc_at(t + 2 + 3);                         /* and JMP $1260 */
        spc_jump(0x1260);
        return;
    }
    t += 4;
    spc_read8(dp(0x20));  spc_write8(dp(0x20), spc->a);      t += 4;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    spc->a = spc_read8((uint16_t)(0x230D + spc->y));
    set_nz(spc->a);                                          t += 5;
    spc->y = (uint8_t)(spc->y + 1);  set_nz(spc->y);         t += 2;
    {   uint16_t at = dp((uint8_t)(0xD0 + spc->x));
        spc_read8(at);  spc_write8(at, spc->y);  }           t += 5;
    spc->y = spc_read8(dp(0x20));  set_nz(spc->y);           t += 3;
    spc_at(t + 6);  spc_call(0x1038);                        t += 8;
    spc_finish(t + 5);                             /* RET */
}

/* ---- $0E9F-$0EB0: the start of the upload. $AA goes to port 0 and $BB to
 *      port 1, and then the chip waits, reading port 0 over and over until
 *      the main processor answers $CC.
 *
 *      This is the routine that once spun until the disk filled: run nested
 *      inside one chip instruction, the main processor never gets its turn
 *      to answer and the wait cannot end. So it is translated the way the
 *      rest of the upload is -- an entry an instruction, every port on the
 *      cycle spc.c touches it -- and the wait at $0EA9 now really is a
 *      wait. ---- */
static void spc_0E9F_upstart(void) {
    Spc *spc = spc_cpu();
    switch (spc->pc) {
    case 0x0E9F:                                   /* MOV A,#$AA */
        spc->a = 0xAA;  set_nz(0xAA);
        spc_at(2);  spc_jump(0x0EA1);  return;
    case 0x0EA1:                                   /* MOV !$00F4,A */
        store_abs(0x00F4, spc->a);
        spc_at(5);  spc_jump(0x0EA4);  return;
    case 0x0EA4:                                   /* MOV A,#$BB */
        spc->a = 0xBB;  set_nz(0xBB);
        spc_at(2);  spc_jump(0x0EA6);  return;
    case 0x0EA6:                                   /* MOV !$00F5,A */
        store_abs(0x00F5, spc->a);
        spc_at(5);  spc_jump(0x0EA9);  return;
    case 0x0EA9:                                   /* MOV A,!$00F4 */
        spc_at(3);
        spc->a = spc_read8(0x00F4);  set_nz(spc->a);
        spc_at(4);  spc_jump(0x0EAC);  return;
    case 0x0EAC:                                   /* CMP A,#$CC */
        cmp_a(0xCC);
        spc_at(2);  spc_jump(0x0EAE);  return;
    case 0x0EAE:                                   /* BNE $0EA9 -- the wait */
        if (!spc->z) { spc_at(4);  spc_jump(0x0EA9); }
        else         { spc_at(2);  spc_jump(0x0EB0); }
        return;
    case 0x0EB0:                                   /* BRA $0ED2 */
        spc_at(4);  spc_jump(0x0ED2);  return;
    default: return;
    }
}

/* ---- $09EE: the tail $09E7 and $1382 share -- what is left after $59 is
 *      taken off goes through $0B85 and lands as a word at $5C. ---- */
static void body_09EE(unsigned t) {
    Spc *spc = spc_cpu();
    spc->c = true;                                           t += 2;
    sbc_a(spc_read8(dp(0x59)));                              t += 3;
    spc->x = spc_read8(dp(0x5A));  set_nz(spc->x);           t += 3;
    spc_at(t + 6);  spc_call(0x0B85);                        t += 8;
    movw_out(0x5C);                                          t += 5;
    spc_finish(t + 5);                             /* RET */
}

/* ---- $09E2, $09F9: clear a word. $09E7: put the note at $5A, turn it into
 *      a pitch at $5B, and let the tail above finish. ---- */
static void spc_09E2(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    movw_out(0x58);                                          t += 5;
    spc_finish(t + 5);                             /* RET */
}

static void spc_09F9(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    movw_out(0x52);                                          t += 5;
    spc_finish(t + 5);                             /* RET */
}

static void spc_09E7(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_read8(dp(0x5A));  spc_write8(dp(0x5A), spc->a);      t += 4;
    spc_at(t + 6);  spc_call(0x0931);                        t += 8;
    spc_read8(dp(0x5B));  spc_write8(dp(0x5B), spc->a);      t += 4;
    body_09EE(t);
}

/* ---- $1382: set the voice up at $0491/$0492 and $5A/$5B, then jump into
 *      $09E7's tail. ---- */
static void spc_1382(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = 0x01;  set_nz(0x01);                            t += 2;
    spc_read8(0x0492);  spc_write8(0x0492, spc->a);          t += 5;
    spc->a = 0x10;  set_nz(0x10);                            t += 2;
    spc_read8(0x0491);  spc_write8(0x0491, spc->a);          t += 5;
    spc_read8(dp(0x5A));  spc_write8(dp(0x5A), spc->a);      t += 4;
    spc->a = 0x10;  set_nz(0x10);                            t += 2;
    spc_read8(dp(0x5B));  spc_write8(dp(0x5B), spc->a);      t += 4;
    body_09EE(t + 3);                              /* JMP $09EE */
}

static void body_09C7(unsigned t);               /* the shared tail, below */

/* ---- $09BB: lay a note down at $02B0 and $02A1 through $0931, and let the
 *      shared tail at $09C7 finish it. ---- */
static void spc_09BB(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    {   uint16_t at = (uint16_t)(0x02B0 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc_at(t + 6);  spc_call(0x0931);                        t += 8;
    {   uint16_t at = (uint16_t)(0x02A1 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc_at(t + 6);  spc_call(0x0931);                        t += 8;
    body_09C7(t);
}

/* ---- $23D7 and $23DD: two more table entries. $23DD asks $118F what kind
 *      of tick this is -- nothing to do, a fresh one for $1260, or kind
 *      three, which retunes through $13EE and $13BD. ---- */
static void spc_23D7(void) {
    unsigned t = 0;
    spc_at(t + 6);  spc_call(0x23CB);                        t += 8;
    spc_at(t + 3);
    spc_jump(0x2255);
}

static void spc_23DD(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_at(t + 6);  spc_call(0x118F);                        t += 8;
    cmp_a(0x00);                                             t += 2;
    if (spc->z) {                                  /* BEQ $23E9 */
        spc_at(t + 4 + 3);                         /* and JMP $1260 */
        spc_jump(0x1260);
        return;
    }
    t += 2;
    cmp_a(0x03);                                             t += 2;
    if (spc->z) {                                  /* BEQ $23EC */
        t += 4;
        spc->a = 0xF9;  set_nz(0xF9);                        t += 2;
        spc_at(t + 6);  spc_call(0x13EE);                    t += 8;
        spc->a = 0x0C;  set_nz(0x0C);                        t += 2;
        spc_at(t + 3);
        spc_jump(0x13BD);
        return;
    }
    spc_finish(t + 2 + 5);                         /* RET */
}

/* ---- $23F6: the other side of the same -- back to silence through $13EE
 *      and $13C6, then on to $2255. ---- */
static void spc_23F6(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    spc_at(t + 6);  spc_call(0x13EE);                        t += 8;
    spc_at(t + 6);  spc_call(0x13C6);                        t += 8;
    spc_at(t + 3);
    spc_jump(0x2255);
}

/* ---- $2335-$23C8: eight table entries of one kind. Each puts a slot
 *      number in X and a value in A and calls one of three workers --
 *      $13F5, $13D5 or $13EA -- and then goes on to $2255. The ones that
 *      use $13D5 leave a pointer at $20/$21 first; those four pointers
 *      ($F21A, $F21D, $F420, $F422) are into the ROM-side tables. ---- */
static unsigned call_xa(unsigned t, uint8_t x, uint8_t a, uint16_t fn) {
    Spc *spc = spc_cpu();
    spc->x = x;  set_nz(x);                                  t += 2;
    spc->a = a;  set_nz(a);                                  t += 2;
    spc_at(t + 6);  spc_call(fn);                            t += 8;
    return t;
}

static unsigned call_ptr(unsigned t, uint8_t x, uint8_t a, uint8_t lo, uint8_t hi) {
    Spc *spc = spc_cpu();
    spc->x = x;  set_nz(x);                                  t += 2;
    spc->a = a;  set_nz(a);                                  t += 2;
    spc_read8(dp(0x20));  spc_write8(dp(0x20), lo);          t += 5;
    spc_read8(dp(0x21));  spc_write8(dp(0x21), hi);          t += 5;
    spc_at(t + 6);  spc_call(0x13D5);                        t += 8;
    return t;
}

static void go_2255(unsigned t) {
    spc_at(t + 3);
    spc_jump(0x2255);
}

static void spc_2335(void) { go_2255(call_xa(0, 0x08, 0xFA, 0x13F5)); }
static void spc_233F(void) { go_2255(call_xa(0, 0x08, 0x01, 0x13F5)); }

static void spc_2349(void) {
    unsigned t = 0;
    t = call_ptr(t, 0x04, 0x01, 0x1A, 0xF2);
    t = call_ptr(t, 0x02, 0x02, 0x1D, 0xF2);
    t = call_ptr(t, 0x06, 0x01, 0x20, 0xF4);
    t = call_ptr(t, 0x0A, 0x01, 0x22, 0xF4);
    go_2255(t);
}

static void spc_2380(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    static const uint8_t slots[] = { 0x02, 0x04, 0x06, 0x0A };
    for (unsigned i = 0; i < sizeof slots / sizeof *slots; i++) {
        spc->x = slots[i];  set_nz(slots[i]);                t += 2;
        spc_at(t + 6);  spc_call(0x13EA);                    t += 8;
    }
    go_2255(t);
}

/* $2397: what kind of tick is it -- nothing, a fresh one for $1260, or kind
 * four, which silences slots $0A and $0C through $13F5. */
static void spc_2397(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_at(t + 6);  spc_call(0x118F);                        t += 8;
    cmp_a(0x00);                                             t += 2;
    if (spc->z) {
        spc_at(t + 4 + 3);                         /* BEQ $23A3, JMP $1260 */
        spc_jump(0x1260);
        return;
    }
    t += 2;
    cmp_a(0x04);                                             t += 2;
    if (spc->z) {                                  /* BEQ $23A6 */
        t += 4;
        t = call_xa(t, 0x0A, 0xC8, 0x13F5);
        spc->x = 0x0C;  set_nz(0x0C);                        t += 2;
        spc->a = 0xC8;  set_nz(0xC8);                        t += 2;
        spc_at(t + 3);
        spc_jump(0x13F5);                          /* a jump, so its RET is ours */
        return;
    }
    spc_finish(t + 2 + 5);                         /* RET */
}

static void spc_23A6(void) {
    Spc *spc = spc_cpu();
    unsigned t = call_xa(0, 0x0A, 0xC8, 0x13F5);
    spc->x = 0x0C;  set_nz(0x0C);                            t += 2;
    spc->a = 0xC8;  set_nz(0xC8);                            t += 2;
    spc_at(t + 3);
    spc_jump(0x13F5);
}

static void spc_23B4(void) {
    unsigned t = 0;
    spc_at(t + 6);  spc_call(0x23CB);                        t += 8;
    go_2255(t);
}

static void spc_23BA(void) {
    unsigned t = 0;
    t = call_xa(t, 0x0A, 0x00, 0x13F5);
    t = call_xa(t, 0x0C, 0x00, 0x13F5);
    go_2255(t);
}

/* ---- Three more families of the same three-instruction shape as the
 *      ninety-seven at $12A0: a value in A, another in Y, and then a jump.
 *      Seventeen go to $0F09 (start a voice on a command stream) and three
 *      to $105B (remember a stream's address). Found the same way, by the
 *      pattern, and served by one routine each. ---- */
static void spc_to_0F09(void) {
    Spc *spc = spc_cpu();
    uint16_t at = spc->pc;
    spc->a = spc_read8((uint16_t)(at + 1));  set_nz(spc->a);
    spc->y = spc_read8((uint16_t)(at + 3));  set_nz(spc->y);
    spc_at(2 + 2 + 3);
    spc_jump(0x0F09);
}

static void spc_to_105B(void) {
    Spc *spc = spc_cpu();
    uint16_t at = spc->pc;
    spc->a = spc_read8((uint16_t)(at + 1));  set_nz(spc->a);
    spc->y = spc_read8((uint16_t)(at + 3));  set_nz(spc->y);
    spc_at(2 + 2 + 3);
    spc_jump(0x105B);
}

/* ---- $09C7 and $13DF: the very same five instructions, kept twice at two
 *      addresses -- the pitch to $B1+X and $02C1+X, and $02B1+X cleared.
 *      $09C7 is also where the chip enters $09BB's routine from elsewhere,
 *      which is why it needed an entry of its own. ---- */
static void body_09C7(unsigned t) {
    Spc *spc = spc_cpu();
    {   uint16_t at = dp((uint8_t)(0xB1 + spc->x));
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 5;
    {   uint16_t at = (uint16_t)(0x02C1 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc->a = 0x00;  set_nz(0x00);                            t += 2;
    {   uint16_t at = (uint16_t)(0x02B1 + spc->x);
        spc_read8(at);  spc_write8(at, spc->a);  }           t += 6;
    spc_finish(t + 5);                             /* RET */
}
static void spc_09C7(void) { body_09C7(0); }
static void spc_13DF(void) { body_09C7(0); }

/* ---- Four one-liners: put A away and come back. ---- */
static void spc_0B30(void) {
    Spc *spc = spc_cpu();
    spc_read8(dp(0x5F));  spc_write8(dp(0x5F), spc->a);
    spc_finish(4 + 5);
}

static void spc_0A13(void) {
    Spc *spc = spc_cpu();
    uint16_t at = (uint16_t)(0x02F0 + spc->x);
    spc_read8(at);  spc_write8(at, spc->a);
    spc_finish(6 + 5);
}

/* $20D6 has no RET of its own: it sets $04B2 and walks straight into the
 * message entry at $20DB. Reading a RET into it was this batch's one real
 * mistake -- four scenarios stayed identical and only animation moved, from
 * sample 1297797, because $20D6 runs just once and late. */
static void spc_20D6(void) {
    Spc *spc = spc_cpu();
    spc->a = 0x04;  set_nz(0x04);
    spc_read8(0x04B2);  spc_write8(0x04B2, spc->a);
    spc_at(2 + 5);
    spc_jump(0x20DB);
}

/* ---- $108F: the $E0 command of the reader. The voice's bit leaves $49,
 *      $47 is cleared, and $093E is given the byte that came with it. ---- */
static void spc_108F(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_push8(spc->x);                                       t += 4;
    spc_push8(spc->a);                                       t += 4;
    spc->a = spc_read8(dp(0x49));  set_nz(spc->a);           t += 3;
    spc->a &= spc_read8(0x04D6);  set_nz(spc->a);            t += 4;
    spc_read8(dp(0x49));  spc_write8(dp(0x49), spc->a);      t += 4;
    spc->a = spc_read8(0x04DF);  set_nz(spc->a);             t += 4;
    spc->x = spc->a;  set_nz(spc->x);                        t += 2;
    spc->a = spc_pop8();                           /* POP sets no flags */ t += 4;
    spc_read8(dp(0x47));  spc_write8(dp(0x47), 0x00);        t += 5;
    spc_at(t + 6);  spc_call(0x093E);                        t += 8;
    spc->x = spc_pop8();                                     t += 4;
    spc_finish(t + 5);                             /* RET */
}

/* ---- $13BD: keep the tempo at $0493 and clear the word at $52. ---- */
static void spc_13BD(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->y = spc->a;  set_nz(spc->y);                        t += 2;
    spc->a = spc_read8(dp(0x53));  set_nz(spc->a);           t += 3;
    spc_read8(0x0493);  spc_write8(0x0493, spc->a);          t += 5;
    spc_at(t + 3);
    spc_jump(0x09F9);
}

/* ---- $231F and $2327: two entries that ask $076C for a sound and go on
 *      to $2255. ---- */
static void sound_2255(uint8_t which) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = which;  set_nz(which);                          t += 2;
    spc_at(t + 6);  spc_call(0x076C);                        t += 8;
    go_2255(t);
}
static void spc_231F(void) { sound_2255(0x1C); }
static void spc_2327(void) { sound_2255(0x1B); }

/* ---- $222E: three slots set through $13F5, then on to $0F09 by way of the
 *      entry at $2243. ---- */
static void spc_222E(void) {
    unsigned t = 0;
    t = call_xa(t, 0x02, 0x5A, 0x13F5);
    t = call_xa(t, 0x04, 0x82, 0x13F5);
    t = call_xa(t, 0x06, 0x32, 0x13F5);
    spc_at(t);
    spc_jump(0x2243);                              /* walks straight in */
}

/* ---- $21BB: start a voice on the stream at $21C9 and then remember the
 *      one at $6AFE. ---- */
static void spc_21BB(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc->a = 0xC9;  set_nz(0xC9);                            t += 2;
    spc->y = 0x21;  set_nz(0x21);                            t += 2;
    spc_at(t + 6);  spc_call(0x0F09);                        t += 8;
    spc->a = 0xFE;  set_nz(0xFE);                            t += 2;
    spc->y = 0x6A;  set_nz(0x6A);                            t += 2;
    spc_at(t + 3);
    spc_jump(0x105B);
}

/* ---- $2271 and $22B0: the last two. Both clear $47 and the low bit of $49
 *      and then set a row of slots -- $093E for the first, $13F1 for three
 *      more, and then two that take a pointer at $20/$21. The two differ
 *      only in the values they hand over: $2271 brings a voice up, $22B0
 *      puts it back to nothing. ---- */
static void spc_2271(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_read8(dp(0x47));  spc_write8(dp(0x47), 0x00);        t += 5;
    {   uint16_t at = dp(0x49);
        spc_write8(at, (uint8_t)(spc_read8(at) & 0xFE));  }   t += 5;
    t = call_xa(t, 0x00, 0x11, 0x093E);
    t = call_xa(t, 0x00, 0x22, 0x13F1);
    t = call_xa(t, 0x0A, 0x22, 0x13F1);
    t = call_xa(t, 0x02, 0xFB, 0x13F1);
    spc->x = 0x04;  set_nz(0x04);                            t += 2;
    spc->a = 0x01;  set_nz(0x01);                            t += 2;
    spc_read8(dp(0x20));  spc_write8(dp(0x20), 0x06);        t += 5;
    spc_read8(dp(0x21));  spc_write8(dp(0x21), 0x03);        t += 5;
    spc_at(t + 6);  spc_call(0x1403);                        t += 8;
    spc->x = 0x06;  set_nz(0x06);                            t += 2;
    spc->a = 0x01;  set_nz(0x01);                            t += 2;
    spc_read8(dp(0x20));  spc_write8(dp(0x20), 0x06);        t += 5;
    spc_read8(dp(0x21));  spc_write8(dp(0x21), 0x03);        t += 5;
    spc_at(t + 6);  spc_call(0x1408);                        t += 8;
    go_2255(t);
}

static void spc_22B0(void) {
    Spc *spc = spc_cpu();
    unsigned t = 0;
    spc_read8(dp(0x47));  spc_write8(dp(0x47), 0x00);        t += 5;
    {   uint16_t at = dp(0x49);
        spc_write8(at, (uint8_t)(spc_read8(at) & 0xFE));  }   t += 5;
    t = call_xa(t, 0x00, 0x02, 0x093E);
    t = call_xa(t, 0x00, 0x00, 0x13F1);
    t = call_xa(t, 0x02, 0x00, 0x13F1);
    t = call_xa(t, 0x0A, 0x00, 0x13F1);
    spc->x = 0x04;  set_nz(0x04);                            t += 2;
    spc_at(t + 6);  spc_call(0x141D);                        t += 8;
    spc->x = 0x06;  set_nz(0x06);                            t += 2;
    spc_at(t + 6);  spc_call(0x141D);                        t += 8;
    go_2255(t);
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
    spc_func_register(0x13EA, spc_13EA);
    spc_func_register(0x0931, spc_0931);
    spc_func_register(0x122C, spc_122C);
    spc_func_register(0x0B97, spc_0B97);
    spc_func_register(0x0DFF, spc_0DFF);
    spc_func_register(0x0A82, spc_0A82);
    spc_func_register(0x0B7A, spc_0B7A);
    spc_func_register(0x0756, spc_0756);
    spc_func_register(0x0994, spc_0994);
    spc_func_register(0x0747, spc_0747);
    spc_func_register(0x1301, spc_1301);
    spc_func_register(0x13D5, spc_13D5);
    spc_func_register(0x2707, spc_2707);
    spc_func_register(0x1170, spc_1170);
    spc_func_register(0x1403, spc_1403);
    spc_func_register(0x1408, spc_1408);
    spc_func_register(0x0E1F, spc_0E1F);
    spc_func_register_part(0x063B, 0x063B, spc_063B);   /* six pieces, one routine */
    spc_func_register_part(0x063B, 0x0640, spc_0640);
    spc_func_register_part(0x063B, 0x0643, spc_0643);
    spc_func_register_part(0x063B, 0x0648, spc_0648);
    spc_func_register_part(0x063B, 0x064A, spc_064A);
    spc_func_register_part(0x063B, 0x064D, spc_064D);
    spc_func_register(0x1395, spc_1395);
    spc_func_register(0x23CB, spc_23CB);
    spc_func_register(0x13C6, spc_13C6);
    spc_func_register(0x0B62, spc_0B62);
    spc_func_register(0x0B42, spc_0B42);
    spc_func_register(0x1430, spc_1430);
    spc_func_register(0x0B85, spc_0B85);
    spc_func_register(0x0DE9, spc_0DE9);
    spc_func_register(0x091F, spc_091F);
    spc_func_register(0x0C94, spc_0C94);
    spc_func_register(0x093B, spc_093B);
    spc_func_register(0x093E, spc_093E);
    spc_func_register(0x0AEA, spc_0AEA);
    spc_func_register(0x0C53, spc_0C53);
    spc_func_register(0x10CF, spc_10CF);
    spc_func_register(0x10E3, spc_10E3);
    spc_func_register(0x10F7, spc_10F7);
    spc_func_register(0x0C44, spc_0C44);
    spc_func_register(0x0BFE, spc_0BFE);
    spc_func_register(0x118F, spc_118F);
    spc_func_register(0x1311, spc_1311);
    spc_func_register(0x065A, spc_065A);
    spc_func_register(0x0D8E, spc_0D8E);
    spc_func_register(0x0CB5, spc_0CB5);
    spc_func_register(0x076C, spc_076C);
    {   /* the ninety-seven message entries; see spc_msg_to_12A0 */
        static const uint16_t msg[] = {
        0x1712, 0x1720, 0x172E, 0x18CA, 0x1917, 0x192A, 0x19F5, 0x1A03,
        0x1A11, 0x1A1F, 0x1A2D, 0x1A3B, 0x1A49, 0x1A57, 0x1A65, 0x1A73,
        0x1A81, 0x1A8F, 0x1A9D, 0x1AAB, 0x1AB9, 0x1AC7, 0x1AD5, 0x1AE3,
        0x1AF1, 0x1AFF, 0x1B0D, 0x1BF3, 0x1C01, 0x1C0F, 0x1C1D, 0x1C2B,
        0x1C39, 0x1C47, 0x1C55, 0x1C63, 0x1C71, 0x1C7F, 0x1C8D, 0x1C9B,
        0x1CA9, 0x1CB7, 0x1CC5, 0x1CD3, 0x1CE1, 0x1D2B, 0x1D39, 0x1D47,
        0x1D55, 0x1D63, 0x1D71, 0x1D7F, 0x1D91, 0x1D9F, 0x1DAD, 0x1DE9,
        0x1DF7, 0x1E05, 0x1E13, 0x1E21, 0x1E2F, 0x1E3D, 0x1E4B, 0x1E59,
        0x1E67, 0x1E75, 0x1E83, 0x1E91, 0x1E9F, 0x1EAD, 0x1EBB, 0x2073,
        0x2082, 0x2090, 0x209E, 0x20AC, 0x20BA, 0x20C8, 0x20DB, 0x20E9,
        0x20F7, 0x2105, 0x2113, 0x2121, 0x212F, 0x213D, 0x214B, 0x2159,
        0x2167, 0x2175, 0x2255, 0x225C, 0x226A, 0x22DF, 0x240A, 0x2426,
        0x2434,
        };
        for (unsigned i = 0; i < sizeof msg / sizeof *msg; i++)
            spc_func_register_part(0x12A0, msg[i], spc_msg_to_12A0);
    }
    spc_func_register(0x0A6A, spc_0A6A);
    spc_func_register(0x101C, spc_101C);
    {   /* the other families of the same shape; see spc_to_0F09 */
        static const uint16_t to0F09[] = {
            0x143E, 0x1741, 0x17A0, 0x193D, 0x19A6, 0x1B1B, 0x1B36, 0x1B4A,
            0x1B67, 0x1B6E, 0x1B75, 0x1BA4, 0x1BAB, 0x1BCC, 0x1BD3, 0x2212,
            0x2243,
        };
        static const uint16_t to105B[] = {
            0x17F6, 0x2191, 0x21C2,
        };
        for (unsigned i = 0; i < sizeof to0F09 / sizeof *to0F09; i++)
            spc_func_register_part(0x0F09, to0F09[i], spc_to_0F09);
        for (unsigned i = 0; i < sizeof to105B / sizeof *to105B; i++)
            spc_func_register_part(0x105B, to105B[i], spc_to_105B);
    }
    spc_func_register(0x2271, spc_2271);
    spc_func_register(0x22B0, spc_22B0);
    spc_func_register(0x09C7, spc_09C7);
    spc_func_register(0x13DF, spc_13DF);
    spc_func_register(0x0B30, spc_0B30);
    spc_func_register(0x0A13, spc_0A13);
    spc_func_register(0x20D6, spc_20D6);
    spc_func_register(0x108F, spc_108F);
    spc_func_register(0x13BD, spc_13BD);
    spc_func_register(0x231F, spc_231F);
    spc_func_register(0x2327, spc_2327);
    spc_func_register(0x222E, spc_222E);
    spc_func_register(0x21BB, spc_21BB);
    spc_func_register(0x2335, spc_2335);
    spc_func_register(0x233F, spc_233F);
    spc_func_register(0x2349, spc_2349);
    spc_func_register(0x2380, spc_2380);
    spc_func_register(0x2397, spc_2397);
    spc_func_register(0x23A6, spc_23A6);
    spc_func_register(0x23B4, spc_23B4);
    spc_func_register(0x23BA, spc_23BA);
    spc_func_register(0x09BB, spc_09BB);
    spc_func_register(0x09E2, spc_09E2);
    spc_func_register(0x09E7, spc_09E7);
    spc_func_register(0x09F9, spc_09F9);
    spc_func_register(0x1382, spc_1382);
    spc_func_register(0x23D7, spc_23D7);
    spc_func_register(0x23DD, spc_23DD);
    spc_func_register(0x23F6, spc_23F6);
    spc_func_register(0x1036, spc_1036);
    spc_func_register(0x1038, spc_1038);
    spc_func_register(0x11FE, spc_11FE);
    spc_func_register(0x1211, spc_1211);
    spc_func_register(0x22ED, spc_22ED);
    spc_func_register(0x1046, spc_1046);
    spc_func_register(0x105B, spc_105B);
    spc_func_register(0x106C, spc_106C);
    spc_func_register(0x0F09, spc_0F09);
    spc_func_register(0x0F42, spc_0F42);
    spc_func_register(0x0F5C, spc_0F5C);
    spc_func_register(0x0EEB, spc_0EEB);
    spc_func_register(0x0EFA, spc_0EFA);
    spc_func_register(0x1D8D, spc_ask_118F);
    spc_func_register_part(0x1D8D, 0x1DE4, spc_ask_118F);
    spc_func_register(0x0A4D, spc_0A4D);
    spc_func_register(0x0A66, spc_0A66);
    spc_func_register(0x1236, spc_1236);
    spc_func_register(0x1244, spc_1244);
    spc_func_register_part(0x0C94, 0x0C91, spc_0C91);
    spc_func_register(0x19C5, spc_19C5);
    spc_func_register(0x19C6, spc_19C6);
    spc_func_register(0x19EC, spc_19EC);
    spc_func_register(0x1252, spc_1252);
    spc_func_register(0x1260, spc_1260);
    spc_func_register(0x12A0, spc_12A0);
    spc_func_register(0x12AF, spc_12AF);
    spc_func_register(0x12B6, spc_12B6);
    spc_func_register(0x2442, spc_2442);
    spc_func_register(0x244B, spc_244B);
    spc_func_register(0x248F, spc_248F);
    spc_func_register(0x24A0, spc_24A0);
    spc_func_register(0x24B1, spc_24B1);
    spc_func_register(0x0500, spc_0500);
    /* ---- the blocks translated an instruction at a turn: the tick loop,
     *      and the upload handshake at $0EB2. Every instruction boundary is
     *      an entry, because in these the boundaries carry the timing; the
     *      block comment above spc_0544_tick has the measurement. The first
     *      address of each row is the block's name, the rest are its other
     *      entries. ---- */
    {
        static const uint16_t tick[]    = { 0x0544, 0x0541, 0x0546, 0x0548, 0 };
        static const uint16_t mixer[]   = { 0x054A, 0x054C, 0x054E, 0x0550, 0x0553,
                                            0x0555, 0x0558, 0x055B, 0x055E, 0x0561,
                                            0x0562, 0x0563, 0x0566, 0 };
        static const uint16_t stir[]    = { 0x0568, 0x056A, 0x056C, 0x056E, 0x0570,
                                            0x0571, 0x0572, 0x0573, 0x0575, 0 };
        static const uint16_t beat[]    = { 0x0577, 0x057A, 0x057C, 0x057D, 0x057F,
                                            0x0580, 0x0581, 0x0583, 0x0585, 0x0587, 0 };
        static const uint16_t voices[]  = { 0x0594, 0x0597, 0x0599, 0x059B, 0x059D,
                                            0x05A0, 0x05A2, 0x05A5, 0x05A8, 0x05AB,
                                            0x05AD, 0x05B0, 0x05B3, 0x05B6, 0 };
        static const uint16_t voices2[] = { 0x05B9, 0x05BC, 0x05BE, 0x05C1, 0x05C4,
                                            0x05C7, 0x05C9, 0x05CC, 0x05CF, 0 };
        static const uint16_t third[]   = { 0x05D2, 0x05D4, 0x05D7, 0x05DA, 0x05DD,
                                            0x05DF, 0 };
        static const uint16_t tempo[]   = { 0x05E1, 0x05E3, 0x05E4, 0x05E5, 0x05E6,
                                            0x05E8, 0x05EA, 0 };
        static const uint16_t idle[]    = { 0x05EC, 0x05EF, 0x05F1, 0x05F4, 0 };
        static const uint16_t steps[]   = { 0x05F6, 0x05F8, 0x05FA, 0x05FC, 0x05FF,
                                            0x0601, 0x0603, 0x0606, 0x0607, 0x0608,
                                            0x060A, 0 };
        static const uint16_t again[]   = { 0x060C, 0x060F, 0 };
        static const uint16_t upstart[] = { 0x0E9F, 0x0EA1, 0x0EA4, 0x0EA6, 0x0EA9,
                                            0x0EAC, 0x0EAE, 0x0EB0, 0 };
        static const uint16_t uphead[]  = { 0x0ED2, 0x0ED5, 0x0ED8, 0x0EDA, 0x0EDD,
                                            0x0EE0, 0x0EE3, 0x0EE5, 0x0EE7, 0x0EEA, 0 };
        static const uint16_t upload[]  = { 0x0EB2, 0x0EB5, 0x0EB7, 0x0EBA, 0x0EBC,
                                            0x0EBF, 0x0EC2, 0x0EC4, 0x0EC5, 0x0EC7,
                                            0x0EC9, 0x0ECB, 0x0ECD, 0x0ED0, 0 };
        static const struct { const uint16_t *at; spc_func_t fn; } blocks[] = {
            { tick,    spc_0544_tick   }, { mixer,   spc_054A_mixer  },
            { stir,    spc_0568_stir   }, { beat,    spc_0577_beat   },
            { voices,  spc_0594_voices }, { voices2, spc_05B9_voices },
            { third,   spc_05D2_third  }, { tempo,   spc_05E1_tempo  },
            { idle,    spc_05EC_idle   }, { steps,   spc_05F6_steps  },
            { again,   spc_060C_again  }, { upload,  spc_0EB2_upload },
            { uphead,  spc_0ED2_upload },
            { upstart, spc_0E9F_upstart },
        };
        for (unsigned b = 0; b < sizeof blocks / sizeof *blocks; b++) {
            const uint16_t *at = blocks[b].at;
            spc_func_register(at[0], blocks[b].fn);
            for (unsigned i = 1; at[i]; i++)
                spc_func_register_part(at[0], at[i], blocks[b].fn);
        }
    }
    spc_func_register(0x07CD, spc_07CD);
    spc_func_register_part(0x07CD, 0x07DB, spc_07DB);
    spc_func_register_part(0x07CD, 0x07F6, spc_07F6);
    spc_func_register_part(0x07CD, 0x081D, spc_081D);
    spc_func_register_part(0x07CD, 0x084D, spc_084D);
    spc_func_register(0x077C, spc_077C);
    spc_func_register(0x0764, spc_0764);
    spc_func_register_part(0x0764, 0x0767, spc_0767);
    spc_func_register_part(0x0764, 0x076A, spc_076A);
    spc_func_register(0x07C8, spc_07C8);
    spc_func_register(0x0784, spc_0784);
    spc_func_register(0x08D2, spc_08D2);
    spc_func_register_part(0x0CB5, 0x0D88, spc_0D88);
    spc_func_register_part(0x065A, 0x06C4, spc_06C4);   /* gedeelde staart */
    spc_func_register_part(0x0D8E, 0x0D6A, spc_0D6A);
    spc_func_register_part(0x0D8E, 0x0D8A, spc_0D8A);
    spc_func_register_part(0x1311, 0x06DA, spc_06DA);   /* $1311 loopt hierin */
    spc_func_register_part(0x10CF, 0x1109, spc_1109);   /* drie ingangen, één lichaam */
}
