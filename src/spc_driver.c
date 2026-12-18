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
}
