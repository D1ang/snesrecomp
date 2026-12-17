/*
 * Memory bus adapter — routes recompiled code memory accesses to
 * LakeSnes's real SNES hardware (PPU, APU, DMA, cart, WRAM).
 *
 * Your recompiled code calls bus_read8/bus_write8 with a 24-bit
 * SNES address (bank:addr). We convert that to a flat 24-bit address
 * and hand it to LakeSnes's snes_read/snes_write, which routes it
 * to the correct hardware component.
 */

#include "snesrecomp/bus.h"
#include "snes.h"
#include "cart.h"
#include "apu.h"
#include "gsu.h"
#include "input.h"

#include <string.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

/* Access to the LakeSnes instance (owned by snesrecomp.c) */
extern Snes *snesrecomp_get_snes(void);

/* Cycle-accurate model: a recompiled function advances the master clock by its
 * real per-instruction cost (autogen emits recomp_tick() calls) so the PPU/APU/
 * auto-joypad stay in phase with genuine timing — fixing the instant-execution
 * skew that makes timing-sensitive / transition functions diverge. Mirrors
 * snes_cpuRead's per-access stepping (dma_handleDma + snes_runCycles). Runtime-
 * gated by SMK_RECOMP_CYCLEACCURATE so the same binary can A/B test instant vs
 * cycle-accurate. */
void recomp_tick(int cycles) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("SMK_RECOMP_CYCLEACCURATE");
        on = e ? atoi(e) : 1;   /* default ON: more correct (fixes timing-sensitive
                                 * funcs) and byte-identical for steady-state ones */
    }
    if (!on || cycles <= 0) return;
    Snes *snes = snesrecomp_get_snes();
    if (!snes) return;
    dma_handleDma(snes->dma, cycles);
    snes_runCycles(snes, cycles);
}

extern void recomp_validate_note_write(uint32_t adr, uint8_t val);

/* Lockstep validation: while set, every WRAM byte native code reads is
 * marked here (bit per WRAM offset), see recomp_interp.c. */
uint8_t *g_bus_read_mark = NULL;

extern bool g_romlog_on;
void romlog_note_native(uint32_t adr);
void romlog_note_write(uint32_t adr, uint8_t val);
bool recomp_frames_native(void);
void romlog_note_wram_write(uint16_t addr);
static inline void mark_wram_read(uint32_t off) {
    g_bus_read_mark[(off & 0x1FFFF) >> 3] |= (uint8_t)(1u << (off & 7));
}

uint8_t bus_read8(uint8_t bank, uint16_t addr) {
    Snes *snes = snesrecomp_get_snes();
    if (!snes) return 0;
    if (g_bus_read_mark) {
        if (bank == 0x7E || bank == 0x7F) mark_wram_read(((uint32_t)(bank - 0x7E) << 16) | addr);
        else if (!(bank & 0x40) && addr < 0x2000) mark_wram_read(addr);
    }
    uint32_t flat = ((uint32_t)bank << 16) | addr;
    if (g_romlog_on) romlog_note_native(flat);   /* ROM access log (romlog.c) */
    return snes_read(snes, flat);
}

/* SNESRECOMP_REG_LOG=<file>: counts the writes the game makes to each
 * hardware register ($2100-$21FF and $4200-$43FF) and writes the tally at
 * exit. It says which chip features a native PPU, APU or DMA would have to
 * carry -- the ones that never see a write need no code at all. */
static unsigned long g_reg_writes[0x400];
static uint8_t g_reg_or[0x400];    /* OR of every value written */
static uint8_t g_reg_seen[0x400][8];   /* the first eight distinct values */
static uint8_t g_reg_nseen[0x400];
void bus_reg_log_dump(void);

static uint8_t g_last_reg_value;
static uint8_t g_last_reg_bank;

static void reg_log_note(uint16_t addr) {
    static int armed;
    if (!armed) {
        const char *path = getenv("SNESRECOMP_REG_LOG");
        armed = (path && *path) ? 1 : -1;
        if (armed == 1) atexit(bus_reg_log_dump);
    }
    if (armed < 0) return;
    /* Only the banks where these addresses are registers: $00-$3F and
     * $80-$BF. In $7E/$7F the same addresses are plain WRAM, and the game
     * writes there all the time -- the canvas lives in bank $7E. */
    if ((g_last_reg_bank & 0x40) != 0) return;
    int i = -1;
    if (addr >= 0x2100 && addr <= 0x21FF) i = addr - 0x2100;
    else if (addr >= 0x4200 && addr <= 0x43FF) i = 0x200 + (addr - 0x4200);
    if (i < 0) return;
    g_reg_writes[i]++;
    g_reg_or[i] |= g_last_reg_value;
    int known = 0;
    for (int k = 0; k < g_reg_nseen[i]; k++)
        if (g_reg_seen[i][k] == g_last_reg_value) { known = 1; break; }
    if (!known && g_reg_nseen[i] < 8) g_reg_seen[i][g_reg_nseen[i]++] = g_last_reg_value;
}

void bus_reg_log_dump(void) {
    const char *path = getenv("SNESRECOMP_REG_LOG");
    if (!path || !*path) return;
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (int i = 0; i < 0x400; i++) {
        if (!g_reg_writes[i]) continue;
        uint16_t a = (i < 0x200) ? (uint16_t)(0x2100 + i) : (uint16_t)(0x4200 + (i - 0x200));
        fprintf(f, "%04X %lu or=%02X waarden=", a, g_reg_writes[i], g_reg_or[i]);
        for (int k = 0; k < g_reg_nseen[i]; k++) fprintf(f, "%s%02X", k ? "," : "", g_reg_seen[i][k]);
        if (g_reg_nseen[i] == 8) fprintf(f, ",...");
        fputc('\n', f);
    }
    fclose(f);
}

void bus_write8(uint8_t bank, uint16_t addr, uint8_t val) {
    g_last_reg_value = val;
    g_last_reg_bank = bank;
    reg_log_note(addr);
    /* The mouse's own speed setting steps on when the console pulses the latch
     * without reading a packet (write 1 then 0 to $4016). That is how a game
     * changes it: Mario Paint's $01:DAF9 strobes until the mouse reports the
     * speed its settings screen asks for. A normal read never writes $4016. */
    if (addr == 0x4016 && (bank & 0x40) == 0) {
        static uint8_t prev_strobe;
        Snes *sn = snesrecomp_get_snes();
        if (!(val & 1) && (prev_strobe & 1) && sn) {
            Input *in[2] = { sn->input1, sn->input2 };
            for (int i = 0; i < 2; i++)
                if (in[i] && in[i]->type == inputDeviceMouse) {
                    in[i]->mouseSpeed = (uint8_t)((in[i]->mouseSpeed + 1) % 3);
                    if (getenv("SNESRECOMP_MOUSE_DEBUG")) fprintf(stderr, "[SPEED] port %d -> %u\n", i + 1, in[i]->mouseSpeed);
                }
        }
        prev_strobe = val;
    }
    Snes *snes = snesrecomp_get_snes();
    if (!snes) return;
    uint32_t flat = ((uint32_t)bank << 16) | addr;
    if (g_romlog_on) romlog_note_write(flat, val);
    snes_write(snes, flat, val);
    recomp_validate_note_write(flat, val);   /* lockstep validation: register writes */

    /* Diagnostic: count/trace ALL CGRAM-data writes (CPU interp + recompiled C
     * both pass through here), to find non-interpreter CGRAM writers. */
    if (addr == 0x2122 && getenv("SMK_CG_DEBUG")) {
        static int n = 0;
        fprintf(stderr, "[CG] #%d $2122 <- %02X (bank=%02X)\n", n++, val, bank);
    }

    /* Diagnostic: trace the DMA channel-0 SETUP registers + trigger with the
     * CPU PC, to see whether the game performs per-DMA setup ($4302 srcL,
     * $4303 srcH, $4304 srcBank, $4305/6 size, $2121 CGADD) before each $420B,
     * or fires $420B with stale channel regs (race-start palette bug). */
    if (getenv("SMK_DMASETUP_DEBUG")) {
        uint16_t pc = (snes->cpu ? snes->cpu->pc : 0);
        uint8_t  k  = (snes->cpu ? snes->cpu->k : 0);
        if (addr == 0x2121 || addr == 0x4300 || addr == 0x4301 ||
            addr == 0x4302 || addr == 0x4303 ||
            addr == 0x4304 || addr == 0x4305 || addr == 0x4306 ||
            addr == 0x420B)
            fprintf(stderr, "[SET] $%04X <- %02X  pc=%02X:%04X\n",
                    addr, val, k, pc);
    }

    /* DMA fix: LakeSnes uses a 2-step state machine for DMA:
     *   Step 1: dmaState 1→2 (arm)
     *   Step 2: dmaState 2→0 (execute transfer)
     * Normally each step happens on successive CPU access cycles.
     * Since recompiled code bypasses the CPU, we call handleDma twice
     * to complete both steps immediately. */
    if (addr == 0x420B || addr == 0x420C) {
        /* Diagnostic: log GPDMA channel params (esp. CGRAM-targeting) so the
         * race-start palette-corrupting transfer can be identified. */
        if (addr == 0x420B && getenv("SMK_DMA_DEBUG")) {
            for (int c = 0; c < 8; c++) {
                if (!(val & (1 << c))) continue;
                fprintf(stderr, "[DMA] ch%d $420B=%02X -> $21%02X  src=%02X:%04X size=%04X mode=%d\n",
                        c, val, snes->dma->channel[c].bAdr,
                        snes->dma->channel[c].aBank, snes->dma->channel[c].aAdr,
                        snes->dma->channel[c].size, snes->dma->channel[c].mode);
            }
        }
        /* With translated C driving the frames a transfer takes no time: see
         * g_dma_atomic in dma.c. */
        extern bool g_dma_atomic;
        bool was_atomic = g_dma_atomic;
        g_dma_atomic = recomp_frames_native();
        dma_handleDma(snes->dma, 8);  /* state 1→2 (arm) */
        dma_handleDma(snes->dma, 8);  /* state 2→0 (execute) */
        g_dma_atomic = was_atomic;
    }
}

uint16_t bus_read16(uint8_t bank, uint16_t addr) {
    uint8_t lo = bus_read8(bank, addr);
    uint16_t next_addr = addr + 1;
    uint8_t next_bank = bank;
    if (next_addr == 0x0000) {
        next_bank++;
    }
    uint8_t hi = bus_read8(next_bank, next_addr);
    return (uint16_t)(lo | (hi << 8));
}

void bus_write16(uint8_t bank, uint16_t addr, uint16_t val) {
    bus_write8(bank, addr, (uint8_t)(val & 0xFF));
    uint16_t next_addr = addr + 1;
    uint8_t next_bank = bank;
    if (next_addr == 0x0000) {
        next_bank++;
    }
    bus_write8(next_bank, next_addr, (uint8_t)(val >> 8));
}

/* --- Direct WRAM access (bypass bus for speed) --- */

uint8_t bus_wram_read8(uint32_t offset) {
    Snes *snes = snesrecomp_get_snes();
    if (!snes) return 0;
    if (g_bus_read_mark) mark_wram_read(offset);
    return snes->ram[offset & 0x1FFFF];
}

void bus_wram_write8(uint32_t offset, uint8_t val) {
    Snes *snes = snesrecomp_get_snes();
    if (!snes) return;
    if (g_romlog_on) romlog_note_wram_write((uint16_t)offset);   /* native writes count too */
    snes->ram[offset & 0x1FFFF] = val;
}

uint16_t bus_wram_read16(uint32_t offset) {
    uint8_t lo = bus_wram_read8(offset);
    uint8_t hi = bus_wram_read8(offset + 1);
    return (uint16_t)(lo | (hi << 8));
}

void bus_wram_write16(uint32_t offset, uint16_t val) {
    bus_wram_write8(offset, (uint8_t)(val & 0xFF));
    bus_wram_write8(offset + 1, (uint8_t)(val >> 8));
}

uint8_t *bus_get_wram(void) {
    Snes *snes = snesrecomp_get_snes();
    if (!snes) return NULL;
    return snes->ram;
}

const uint8_t *bus_get_rom(uint32_t *size_out) {
    Snes *snes = snesrecomp_get_snes();
    if (!snes || !snes->cart) return NULL;
    if (size_out) *size_out = snes->cart->romSize;
    return snes->cart->rom;
}

void bus_apu_write_ram(uint16_t spc_addr, uint8_t val) {
    Snes *snes = snesrecomp_get_snes();
    if (!snes || !snes->apu) return;
    snes->apu->ram[spc_addr] = val;
}

uint8_t bus_apu_read_ram(uint16_t spc_addr) {
    Snes *snes = snesrecomp_get_snes();
    if (!snes || !snes->apu) return 0;
    return snes->apu->ram[spc_addr];
}

void bus_run_cycles(int master_cycles) {
    Snes *snes = snesrecomp_get_snes();
    if (!snes || !snes->apu) return;
    /* Convert master cycles to APU cycles.
     * NTSC: APU runs at ~1.024 MHz, master clock ~21.477 MHz.
     * Ratio is roughly 1 APU cycle per 21 master cycles,
     * but LakeSnes uses fractional accumulation internally.
     * We directly run the APU for an equivalent number of cycles. */
    int apu_cycles = master_cycles;  /* 1:1 works — apu_runCycles counts SPC clocks */
    apu_runCycles(snes->apu, apu_cycles);
}

/* --- GSU / Super FX access ---
 * Thin wrappers over the LakeSnes GSU. GSU MMIO ($3000-$303F, cache $3100-$32FF,
 * work RAM $60-$71) already routes through snes_read/write -> cart_read/write
 * (cart type 6 = LoROM+SuperFX); these are conveniences for recompiled code that
 * pokes the GSU directly (e.g. writing R15 hi to kick off a program run). */

bool bus_has_gsu(void) {
    Snes *snes = snesrecomp_get_snes();
    return snes && snes->cart && snes->cart->gsu;
}

uint8_t bus_gsu_read(uint16_t addr) {
    Snes *snes = snesrecomp_get_snes();
    if (!snes || !snes->cart || !snes->cart->gsu) return 0;
    return gsu_read(snes->cart->gsu, addr);
}

void bus_gsu_write(uint16_t addr, uint8_t val) {
    Snes *snes = snesrecomp_get_snes();
    if (!snes || !snes->cart || !snes->cart->gsu) return;
    gsu_write(snes->cart->gsu, addr, val);
}

void bus_gsu_run(void) {
    Snes *snes = snesrecomp_get_snes();
    if (!snes || !snes->cart || !snes->cart->gsu) return;
    gsu_run(snes->cart->gsu);
}

