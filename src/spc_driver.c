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

void spc_funcs_register_all(void) {
    spc_func_register(0x13EE, spc_13EE);
    spc_func_register(0x13F1, spc_13F1);
}
