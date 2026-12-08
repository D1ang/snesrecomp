/*
 * The 65816 that isn't there.
 *
 * Built in place of LakeSnes's cpu.c when SNESRECOMP_EMULATED_CPU is OFF:
 * the game then runs only as translated C, and no cartridge instruction can
 * be executed at all. The state struct stays -- diagnostics and the save
 * state read its registers -- but the opcode interpreter is gone from the
 * binary, so a routine that was never translated cannot quietly fall back
 * to emulation. It stops, and says which address asked for it.
 *
 * Keep the emulated processor (the default) for the validation runs: the
 * lockstep harness in tools/conformance.py needs the cartridge's own code
 * to compare the translated routines against.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"

/* The hook the timed loop hangs its native bodies on. Nothing calls it here:
 * no opcode is ever fetched, so it stays the null it starts as. */
bool (*g_cpuRecompHook)(Cpu *) = NULL;

Cpu *cpu_init(void *mem, CpuReadHandler read, CpuWriteHandler write, CpuIdleHandler idle) {
    Cpu *cpu = (Cpu *)malloc(sizeof(Cpu));
    if (!cpu) return NULL;
    memset(cpu, 0, sizeof(Cpu));
    cpu->mem = mem;
    cpu->read = read;
    cpu->write = write;
    cpu->idle = idle;
    return cpu;
}

void cpu_free(Cpu *cpu) { free(cpu); }

void cpu_reset(Cpu *cpu, bool hard) {
    if (!cpu) return;
    (void)hard;
    cpu->sp = 0x01FF;
    cpu->e = true;
    cpu->i = true;
    cpu->waiting = cpu->stopped = false;
}

void cpu_handleState(Cpu *cpu, StateHandler *sh) { (void)cpu; (void)sh; }

void cpu_nmi(Cpu *cpu) { (void)cpu; }        /* the C drives its own frames */
void cpu_setIrq(Cpu *cpu, bool state) { (void)cpu; (void)state; }

void cpu_runOpcode(Cpu *cpu) {
    fprintf(stderr,
            "snesrecomp: this build has no emulated 65816, and $%02X:%04X was "
            "asked to run cartridge code.\nThat routine still needs translating; "
            "build with -DSNESRECOMP_EMULATED_CPU=ON to run it emulated.\n",
            cpu ? cpu->k : 0, cpu ? cpu->pc : 0);
    exit(3);
}
