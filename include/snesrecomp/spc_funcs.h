#ifndef SNESRECOMP_SPC_FUNCS_H
#define SNESRECOMP_SPC_FUNCS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct Spc;

/* A translated routine of the sound driver. It runs with the chip's state
 * in place and ends by calling spc_return(), which is its RET. */
typedef void (*spc_func_t)(void);

void spc_func_register(uint16_t addr, spc_func_t func);
/* One piece of a routine that is registered in pieces; `group` is the
 * address the whole routine starts at, for SNESRECOMP_SPC_ONLY. */
void spc_func_register_part(uint16_t group, uint16_t addr, spc_func_t func);
void spc_funcs_install(struct Spc *spc);
void spc_funcs_register_all(void);   /* written by hand, one call per routine */
void spc_funcs_report(void);         /* SNESRECOMP_SPC_FUNCS=<file> */

/* The chip, for a translated routine to work on. */
struct Spc *spc_cpu(void);
uint8_t  spc_read8(uint16_t addr);
uint16_t spc_read16(uint16_t addr);
void     spc_write8(uint16_t addr, uint8_t val);
void     spc_push8(uint8_t val);
uint8_t  spc_pop8(void);
void     spc_return(void);
void     spc_call(uint16_t addr);      /* run another routine of the driver */
/* Hand the chip a CALL rather than running the callee nested; needed when
 * the callee waits on the other processor. See spc_func_table.c. */
void     spc_call_handover(unsigned at, uint16_t callee, uint16_t ret);
void     spc_jump(uint16_t addr);      /* carry on there instead of returning */
void     spc_at(unsigned cycle);       /* wait until this cycle of the routine */
void     spc_finish(unsigned cycles);  /* RET, then pad the chip's clock */

#ifdef __cplusplus
}
#endif

#endif /* SNESRECOMP_SPC_FUNCS_H */
