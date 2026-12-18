/*
 * snesrecomp core lifecycle — init, frame, shutdown.
 *
 * This is the glue that ties LakeSnes hardware, the recomp CPU state,
 * and the SDL2 platform layer together into one clean package.
 */

#include "snesrecomp/snesrecomp.h"
#include "snesrecomp/spc_funcs.h"
#include "snesrecomp/mp_session.h"
#include "snesrecomp/menu_overlay.h"
#include "snes.h"
#include "ppu.h"
#include "cart.h"
#include "input.h"
#include "apu.h"
#include "dsp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The LakeSnes instance that provides all real SNES hardware */
static Snes *s_snes = NULL;

/* Pixel buffer for PPU output (512x478x4 = ~978 KB) */
/* ppu_putPixels writes/clears up to 480 rows (the overscan-centred layout +
 * trailing memset), so the buffer must hold 480 rows even though we only show
 * 478 — a 478-row buffer overflows by 4096 bytes into adjacent statics. */
static uint8_t s_pixel_buf[512 * 480 * 4];

/* Audio sample buffer: the whole DSP ring (stereo). */
#define DSP_RING 0x400
static int16_t s_audio_buf[DSP_RING * 2];
static uint16_t s_audio_read; /* DSP sample position handed out so far */

/* Queue exactly the samples the DSP produced since the previous frame (about
 * 641 per PAL frame, 534 per NTSC frame). */
/* apu->cycles at the last frame of sound handed out, shared by the frame end
 * and the wait tick below so neither gives the chip time the other already did. */
static uint32_t s_apu_frame_prev;
static bool s_rom_pal;          /* what the cartridge header says */
static bool s_audio_rate_dirty = true;

static void snesrecomp_output_audio(void) {
    const Dsp *dsp = s_snes->apu->dsp;
    uint16_t end = dsp->sampleOffset;
    int n = (uint16_t)(end - s_audio_read);
    {   /* SNESRECOMP_AUDIO_LOG: samples a frame, and how often the sound chip
         * made more than the ring holds (those samples are lost: the chip was
         * given more time than a frame between two drains). */
        static int on = -1, k, lo = 1 << 30, hi, over;
        static long total;
        if (on < 0) on = getenv("SNESRECOMP_AUDIO_LOG") != NULL;
        if (on) {
            total += n;
            if (n < lo) lo = n;
            if (n > hi) hi = n;
            over += n > DSP_RING;
            if (++k % 300 == 0) {
                fprintf(stderr, "samples: call %d, %d-%d per call, %d over the ring, %ld total\n",
                        k, lo, hi, over, total);
                lo = 1 << 30; hi = 0;
            }
        }
    }
    if (n > DSP_RING) n = s_snes->palTiming ? 641 : 534; /* reset or state load */
    for (int i = 0; i < n; i++) {
        int at = (uint16_t)(end - n + i) & (DSP_RING - 1);
        s_audio_buf[i * 2] = dsp->sampleBuffer[at * 2];
        s_audio_buf[i * 2 + 1] = dsp->sampleBuffer[at * 2 + 1];
    }
    {   /* SNESRECOMP_AUDIO_DUMP=<file>: the samples themselves, 16-bit
         * stereo as the chip made them. Two builds can then be compared
         * sample for sample -- the sound's equivalent of the tour's
         * screenshots, and the only honest way to tell whether a sound
         * chip of our own does the same thing as the emulated one. */
        static FILE *dump; static int tried;
        if (!tried) {
            const char *path = getenv("SNESRECOMP_AUDIO_DUMP");
            dump = (path && *path) ? fopen(path, "wb") : NULL;
            tried = 1;
        }
        if (dump && n > 0) fwrite(s_audio_buf, sizeof(int16_t), (size_t)n * 2, dump);
    }
    s_audio_read = end;
    s_apu_frame_prev = s_snes->apu->cycles;   /* the chip's time is accounted for */
    platform_queue_audio(s_audio_buf, n);
}

Snes *snesrecomp_get_snes(void) {
    return s_snes;
}

uint16_t snesrecomp_read_vram(uint16_t word_addr) {
    if (!s_snes || !s_snes->ppu) return 0;
    return s_snes->ppu->vram[word_addr & 0x7FFF];
}

/*
 * Dump a compact binary snapshot of guest state (WRAM + VRAM) for lockstep
 * divergence analysis. Modeled on the snesrev zelda3 verification harness:
 * run the same ROM under two execution paths (pure interpreter as the
 * ground-truth reference vs. recompiled functions), snapshot every frame,
 * and diff to find the first WRAM/VRAM address that diverges — i.e. the
 * first incorrect recompiled function.
 *
 * Format (little-endian, matches the x86 host):
 *   char  magic[8]  = "SMKSNAP2"
 *   u32   wram_size = 0x20000
 *   u32   vram_size = 0x10000   (bytes; 0x8000 words)
 *   u32   cgram_size = 0x200    (bytes; 0x100 words)
 *   u8    wram[wram_size]
 *   u8    vram[vram_size]       (raw uint16 array, low byte first)
 *   u8    cgram[cgram_size]     (raw uint16 array, low byte first)
 *
 * CGRAM is included because Mode-7 BG1 garbling can be a palette fault as
 * easily as a char-data fault; comparing both against a Mesen2 reference dump
 * (tools/mesen/dump_snapshot.lua emits this exact format) isolates which.
 * The diff tool still reads the older "SMKSNAP1" (no cgram) for back-compat.
 */
void snesrecomp_dump_snapshot(const char *filepath) {
    if (!s_snes || !s_snes->ppu) return;
    FILE *f = fopen(filepath, "wb");
    if (!f) {
        fprintf(stderr, "snesrecomp: failed to open snapshot '%s'\n", filepath);
        return;
    }
    const uint32_t wram_size = 0x20000;
    const uint32_t vram_size = 0x10000;  /* 0x8000 words * 2 bytes */
    const uint32_t cgram_size = 0x200;   /* 0x100 words * 2 bytes */
    fwrite("SMKSNAP2", 1, 8, f);
    fwrite(&wram_size, sizeof(uint32_t), 1, f);
    fwrite(&vram_size, sizeof(uint32_t), 1, f);
    fwrite(&cgram_size, sizeof(uint32_t), 1, f);
    fwrite(s_snes->ram, 1, wram_size, f);
    fwrite(s_snes->ppu->vram, 1, vram_size, f);
    fwrite(s_snes->ppu->cgram, 1, cgram_size, f);
    fclose(f);
}

int snesrecomp_parse_args(int argc, char **argv) {
    bool headless = false;
    const char *record = NULL;
    int out = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--headless")) headless = true;
        else if (!strcmp(argv[i], "--record") && i + 1 < argc) { record = argv[++i]; headless = true; }
        else argv[out++] = argv[i];
    }
    if (headless) platform_set_headless(record);
    argv[out] = NULL;
    return out;
}

bool snesrecomp_init(const char *window_title, int scale) {
    /* Create LakeSnes instance (allocates CPU, PPU, APU, DMA, Cart) */
    s_snes = snes_init();
    /* The sound driver's translated routines take over from the chip
     * wherever one exists; with none registered this changes nothing. */
    spc_funcs_install(s_snes->apu->spc);
    if (!s_snes) {
        fprintf(stderr, "snesrecomp: failed to create SNES instance\n");
        return false;
    }

    /* Set pixel format to RGBX (matches SDL RGBX8888) */
    snes_setPixelFormat(s_snes, pixelFormatRGBX);

    /* Point PPU pixel output at our buffer */
    snes_setPixels(s_snes, s_pixel_buf);

    /* Initialize recomp CPU state */
    recomp_cpu_reset();

    /* Note: func_table_init() is intentionally NOT called here.
     * RECOMP_PATCH static constructors run before main() and populate the
     * dispatch table; init() would wipe them. The table is zero-initialized
     * by C static-storage semantics, so no explicit reset is needed.
     * Call func_table_init() yourself only if you need to clear the table. */

    /* Initialize SDL2 platform */
    if (!platform_init(window_title, scale)) {
        fprintf(stderr, "snesrecomp: failed to initialize platform\n");
        snes_free(s_snes);
        s_snes = NULL;
        return false;
    }

    printf("snesrecomp: initialized (LakeSnes backend)\n");
    return true;
}

/* Battery RAM to and from a file, for test tours that start from a saved
 * game: SNESRECOMP_SRAM_LOAD=<file> fills SRAM after the ROM is loaded,
 * SNESRECOMP_SRAM_DUMP=<file> writes it at exit. */
static char s_sram_dump[512];
static void sram_dump_at_exit(void) {
    Snes *sn = snesrecomp_get_snes();
    if (!sn || !sn->cart || !sn->cart->ram || !sn->cart->ramSize) return;
    FILE *f = fopen(s_sram_dump, "wb");
    if (!f) return;
    fwrite(sn->cart->ram, 1, sn->cart->ramSize, f);
    fclose(f);
}
static void sram_files_init(void) {
    Snes *sn = snesrecomp_get_snes();
    if (!sn || !sn->cart || !sn->cart->ram || !sn->cart->ramSize) return;
    const char *in = getenv("SNESRECOMP_SRAM_LOAD");
    if (in && *in) {
        FILE *f = fopen(in, "rb");
        if (f) {
            size_t n = fread(sn->cart->ram, 1, sn->cart->ramSize, f);
            fclose(f);
            fprintf(stderr, "snesrecomp: SRAM loaded from %s (%zu bytes)\n", in, n);
        } else {
            fprintf(stderr, "snesrecomp: cannot read SRAM file %s\n", in);
        }
    }
    const char *out = getenv("SNESRECOMP_SRAM_DUMP");
    if (out && *out) {
        snprintf(s_sram_dump, sizeof s_sram_dump, "%s", out);
        atexit(sram_dump_at_exit);
    }
}

bool snesrecomp_load_rom(const char *path) {
    if (!s_snes) return false;

    /* An asset pack (a directory with pack.idx) instead of a ROM file */
    extern bool pack_load(const char *path, uint8_t **out, long *out_size);
    uint8_t *pdata; long psize;
    long size = 0;
    if (pack_load(path, &pdata, &psize)) {
        size = psize;
        bool pok = snes_loadRom(s_snes, pdata, (int)psize);
        free(pdata);
        if (!pok) { fprintf(stderr, "snesrecomp: LakeSnes rejected the pack's ROM image\n"); return false; }
        goto loaded;
    }

    /* Read ROM file into memory */
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "snesrecomp: failed to open ROM: %s\n", path);
        return false;
    }

    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);

    uint8_t *data = malloc((size_t)size);
    if (!data) {
        fclose(f);
        return false;
    }

    size_t read = fread(data, 1, (size_t)size, f);
    fclose(f);

    if ((long)read != size) {
        fprintf(stderr, "snesrecomp: failed to read ROM (%zu of %ld bytes)\n", read, size);
        free(data);
        return false;
    }

    /* Let LakeSnes handle header detection, mapping type, region, etc. */
    bool ok = snes_loadRom(s_snes, data, (int)size);
    free(data);

    if (!ok) {
        fprintf(stderr, "snesrecomp: LakeSnes rejected the ROM\n");
        return false;
    }

loaded:
    s_rom_pal = s_snes->palTiming;
    /* Re-point pixel output (reset clears it) */
    snes_setPixels(s_snes, s_pixel_buf);

    snesrecomp_apply_frame_rate();

    printf("snesrecomp: ROM loaded successfully\n");
    { extern void romlog_init(uint32_t rom_size); romlog_init((uint32_t)size); }
    sram_files_init();
    return true;
}

/* Set by lockstep validation while a native body runs on a throwaway copy of
 * the machine: a frame presented there would advance the capture clock, the
 * mouse script and the host window for real. recomp_interp.c reads
 * g_recomp_frame_touched to mark the check as skipped. */
bool g_recomp_validating = false;
bool g_recomp_frame_touched = false;

/* A European cartridge is a 50 Hz machine, and that is what it gets by
 * default. On a 60 Hz monitor five frames out of six are held one refresh
 * too long, which reads as a judder, so the machine can be run as a 60 Hz
 * one instead: the game then goes at the pace of the American cartridge,
 * a fifth quicker, and the sound chip keeps its own clock and its pitch.
 * SNESRECOMP_RATE=50|60 decides it for a test run, the Video menu otherwise. */
void snesrecomp_apply_frame_rate(void) {
    if (!s_snes) return;
    const char *env = getenv("SNESRECOMP_RATE");
    bool pal = env ? atoi(env) < 60                 /* a test run says which */
                   : (menu_overlay_get_rate60() ? false : s_rom_pal);
    if (pal != s_snes->palTiming) {
        s_snes->palTiming = pal;
        s_audio_rate_dirty = true;
    }
    if (s_audio_rate_dirty) {
        platform_set_frame_rate(pal ? 50.007 : 60.098);
        s_audio_rate_dirty = false;
    }
}

bool snesrecomp_begin_frame(void) {
    if (g_recomp_validating) { g_recomp_frame_touched = true; return true; }
    snesrecomp_apply_frame_rate();
    /* Poll SDL events */
    if (!platform_poll_events()) {
        return false;
    }

    /* Update input and feed into LakeSnes */
    recomp_input_update();

    /* Perform the auto-joypad read that real hardware does each vblank.
     * snesrecomp bypasses the LakeSnes per-cycle CPU loop (where this would
     * normally fire), so the auto-read registers $4218-$421F would otherwise
     * never be populated and recompiled code would see no input. */
    if (s_snes) snes_doAutoJoypad(s_snes);

    return true;
}


/*
 * Deterministic headless capture — makes visual regressions reproducible
 * instead of racing a stopwatch against a live window.
 *
 *   SNESRECOMP_SHOT_FRAMES="120,300,600"  screenshot after those frame numbers
 *   SNESRECOMP_EXIT_FRAME=700             exit(0) once that frame has presented
 *
 * Frames are counted per presented frame, so the same build + ROM always
 * captures the same moment. Unset (the default) costs one getenv on frame 1.
 */
static void snesrecomp_capture_tick(void) {
    static int  s_frame_no   = 0;
    static int  s_parsed     = 0;
    static int  s_shots[256];
    static int  s_shot_count = 0;
    static long s_exit_frame = -1;

    if (!s_parsed) {
        s_parsed = 1;
        const char *f = getenv("SNESRECOMP_SHOT_FRAMES");
        if (f) {
            while (*f && s_shot_count < 256) {
                char *end;
                long v = strtol(f, &end, 10);
                if (end == f) break;
                s_shots[s_shot_count++] = (int)v;
                f = (*end == ',') ? end + 1 : end;
            }
        }
        const char *e = getenv("SNESRECOMP_EXIT_FRAME");
        if (e) s_exit_frame = strtol(e, NULL, 10);
    }
    if (!s_shot_count && s_exit_frame < 0) return;

    s_frame_no++;
    for (int i = 0; i < s_shot_count; i++) {
        if (s_shots[i] != s_frame_no) continue;
        platform_request_screenshot();
        /* SNESRECOMP_DUMP_PREFIX=ref -> ref_f000300.ppu.txt alongside the PNG,
         * so a recomp run and a real-frame run can be diffed at the same frame. */
        const char *pfx = getenv("SNESRECOMP_DUMP_PREFIX");
        if (pfx) {
            char path[512];
            snprintf(path, sizeof(path), "%s_f%06d.ppu.txt", pfx, s_frame_no);
            snesrecomp_dump_ppu(path);
            snprintf(path, sizeof(path), "%s_f%06d.snap", pfx, s_frame_no);
            snesrecomp_dump_snapshot(path);
        }
    }
    if (s_exit_frame >= 0 && s_frame_no >= s_exit_frame) {
        fprintf(stderr, "snesrecomp: exit frame %ld reached\n", s_exit_frame);
        platform_shutdown();
        exit(0);
    }
}

/* A loop that polls the sound chip gives it time as it spins. On hardware
 * that time is frames: the music plays on, the picture stays up and the
 * answer comes when it comes. Here the spin runs inside one frame, so the
 * chip could race a second ahead, more than the sample ring holds, and the
 * music would jump when the frame finally ended. Such a loop calls this,
 * which hands out the sound a frame at a time, at the frame's own pace.
 * Nothing is drawn: the picture has not changed, and counting a frame here
 * would shift every screenshot a test tour takes. */
/* A line of the PPU's visible state, for diagnostics: brightness, blank,
 * mode, and which layers are switched on. */
void snesrecomp_ppu_state(char *buf, size_t n) {
    if (!buf || !n) return;
    buf[0] = 0;
    if (!s_snes || !s_snes->ppu) return;
    Ppu *p = s_snes->ppu;
    int on = 0;
    for (int i = 0; i < 5; i++) on |= (p->layer[i].mainScreenEnabled ? 1 : 0) << i;
    snprintf(buf, n, "bright=%d blank=%d mode=%d lagen=%02X scroll=%d,%d",
             p->brightness, p->forcedBlank ? 1 : 0, p->mode, on,
             p->bgLayer[0].hScroll, p->bgLayer[0].vScroll);
}

/* The tile memory, for diagnostics: all 64 KB of VRAM. */
void snesrecomp_copy_vram(uint8_t *dst64k) {
    if (!s_snes || !s_snes->ppu || !dst64k) return;
    memcpy(dst64k, s_snes->ppu->vram, 0x10000);
}

/* The sprite table, for diagnostics: 512 bytes of OAM plus the 32 high bytes. */
void snesrecomp_copy_oam(uint8_t *dst544) {
    if (!s_snes || !s_snes->ppu || !dst544) return;
    memcpy(dst544, s_snes->ppu->oam, 512);
    memcpy(dst544 + 512, s_snes->ppu->highOam, 32);
}

void snesrecomp_wait_tick(void) {
    if (!s_snes || !s_snes->apu || g_recomp_validating) return;
    long want = (s_snes->palTiming ? 641 : 534) * 32;
    if ((long)(uint32_t)(s_snes->apu->cycles - s_apu_frame_prev) < want) return;
    snesrecomp_output_audio();                /* which sets the clock forward */
    platform_frame_sync();
}

void snesrecomp_end_frame(void) {
    if (!s_snes) return;
    if (g_recomp_validating) { g_recomp_frame_touched = true; return; }

    /* In the timed loop frames come from the emulated machine. A native routine
     * that gets here waits for frames without being a framed intercept: from
     * then on the timing (picture and sound) is wrong. */
    extern bool recomp_timed_native_active(void);
    static bool warned = false;
    if (recomp_timed_native_active() && !warned) {
        warned = true;
        fprintf(stderr, "snesrecomp: native code presented its own frame "
                "(intercept $%02X:%04X)\n", s_snes->cpu->k, s_snes->cpu->pc);
    }

    /* Start-of-frame PPU bookkeeping (toggles evenFrame, resets mosaic, etc.) */
    ppu_handleFrameStart(s_snes->ppu);
    s_snes->input2->scopeLatched = false; /* reset Super Scope latch for new frame */

    /* Initialize HDMA for this frame. snesrecomp renders scanlines manually and
     * never steps the per-cycle CPU loop where LakeSnes normally runs HDMA, so
     * we drive it here (untimed). Without this, per-scanline register effects
     * (Mode-7 BGMODE switching, matrix updates, window/color raster effects)
     * never apply — e.g. SMK's track plane never enters Mode 7. */
    if (s_snes->dma) dma_hdmaInitFrame(s_snes->dma);

    /* Diagnostic: when SMK_HDMA_DEBUG is set, on the first Mode-7 frame report
     * which registers the active HDMA channels target and CGRAM before/after
     * the scanline loop. Used to confirm whether per-scanline HDMA clobbers the
     * Mode-7 palette (CGRAM). One-shot. */
    static int s_hdma_dbg_done = 0;
    int hdma_dbg = getenv("SMK_HDMA_DEBUG") && !s_hdma_dbg_done &&
                   s_snes->ppu->mode == 7;
    if (hdma_dbg) {
        s_hdma_dbg_done = 1;
        fprintf(stderr, "[HDMA_DEBUG] mode=7 frame, active HDMA channels:\n");
        for (int c = 0; c < 8; c++) {
            if (s_snes->dma->channel[c].hdmaActive)
                fprintf(stderr, "  ch%d -> $21%02X (mode=%d aBank=%02X aAdr=%04X)\n",
                        c, s_snes->dma->channel[c].bAdr,
                        s_snes->dma->channel[c].mode,
                        s_snes->dma->channel[c].aBank,
                        s_snes->dma->channel[c].aAdr);
        }
        fprintf(stderr, "  CGRAM[0..7] BEFORE scanline HDMA: ");
        for (int i = 0; i < 8; i++) fprintf(stderr, "%04X ", s_snes->ppu->cgram[i]);
        fprintf(stderr, "\n");
    }

    /* Run all PPU scanlines for the frame */
    for (int line = 1; line <= 224; line++) {
        /* Apply this scanline's HDMA register writes before rendering it
         * (real hardware does HDMA during the preceding HBlank). */
        if (s_snes->dma) dma_hdmaRunLine(s_snes->dma);
        ppu_runLine(s_snes->ppu, line);

        /*
         * Super Scope beam detection: when the PPU renders the scanline
         * the scope is aimed at, trigger a counter latch. This simulates
         * the photodiode firing when the CRT beam passes the target.
         * snes_runCycle() isn't used in recomp, so we do it here.
         */
        if (s_snes->input2->type == inputDeviceSuperScope &&
            s_snes->ppuLatch && !s_snes->input2->scopeOffscreen &&
            !s_snes->input2->scopeLatched) {
            uint16_t targetV = s_snes->input2->scopeY + 1;
            if ((uint16_t)line == targetV) {
                s_snes->ppu->hCount = s_snes->input2->scopeX + 22;
                s_snes->ppu->vCount = targetV;
                s_snes->ppu->countersLatched = true;
                s_snes->input2->scopeLatched = true;
            }
        }
    }
    ppu_handleVblank(s_snes->ppu);

    if (hdma_dbg) {
        fprintf(stderr, "  CGRAM[0..7] AFTER  scanline HDMA: ");
        for (int i = 0; i < 8; i++) fprintf(stderr, "%04X ", s_snes->ppu->cgram[i]);
        fprintf(stderr, "\n");
    }

    /* Copy rendered pixels from PPU internal buffer to output buffer */
    snes_setPixels(s_snes, s_pixel_buf);

    /* Give the sound chip exactly one frame of time. Code that waits for the
     * sound chip runs it a little already (bus_run_cycles), so run only what
     * is still owed, or the chip would gain time every frame: it would play
     * too fast and too high, and the sound output would overrun. */
    {
        static long owed;
        long want = (s_snes->palTiming ? 641 : 534) * 32;
        {   /* how much time the chip took this frame, against the frame's own */
            static int on = -1, k;
            if (on < 0) on = getenv("SNESRECOMP_AUDIO_LOG") != NULL;
            long got = (long)(uint32_t)(s_snes->apu->cycles - s_apu_frame_prev);
            if (on && ++k % 300 == 0)
                fprintf(stderr, "apu: frame %d, %ld of %ld cycles this frame (%.2fx)\n",
                        k, got, want, (double)got / want);
        }
        owed += want - (long)(uint32_t)(s_snes->apu->cycles - s_apu_frame_prev);
        if (owed > 4 * want) owed = 4 * want;      /* after a pause, do not race */
        if (owed < -2 * want) owed = -2 * want;
        if (owed > 0) owed -= apu_runCycles(s_snes->apu, (int)owed);
            s_apu_frame_prev = s_snes->apu->cycles;
    }

    /* Present video */
    snesrecomp_capture_tick();
    { extern void romlog_note_frame(void); romlog_note_frame(); }
    platform_present_frame(s_pixel_buf);

    /* Queue audio */
    snesrecomp_output_audio();

    /* Frame sync */
    platform_frame_sync();
}

/* ---- Real-frame path ----
 * Runs the genuine ROM via LakeSnes's full cycle-accurate frame (CPU + NMI +
 * per-scanline HDMA + PPU, real timing) — identical to how tools/lakesnes_ref
 * renders. Use this to play gameplay the recomp's per-frame shells can't yet
 * drive (the Mode-7 race's multi-frame init / fade-in never completes under the
 * shells, which drop the vblank waits the init loops on). No recomp boot chain
 * or NMI/main shells are involved; snes->cpu boots from the reset vector on the
 * first call. Mirrors begin_frame/end_frame so main.c can swap modes. */
/* Netplay per-frame orchestration (generic; menu starts/stops the session).
 * On the first connected frame the host sends its save-state and the client
 * loads it (so both share an identical starting point); thereafter each frame
 * exchanges the local pad for the remote's and feeds the synchronized pair to
 * controllers 1 (host) and 2 (client). Lockstep keeps the two deterministic
 * emulations in sync. */
static void snesrecomp_mp_update(void) {
    static bool synced = false;
    if (mp_get_state() != MP_CONNECTED) { synced = false; return; }
    if (!s_snes) return;

    if (!synced) {
        if (mp_is_host()) {
            uint8_t *buf = (uint8_t *)malloc(1 << 20);
            if (buf) { int sz = snes_saveState(s_snes, buf); mp_send_blob(buf, sz); free(buf); }
        } else {
            uint8_t *buf = NULL; int sz = 0;
            if (mp_recv_blob(&buf, &sz)) { snes_loadState(s_snes, buf, sz); free(buf); }
        }
        synced = true;
    }

    /* The local player drives controller 1's bindings; route it to the right
     * port and take the remote's for the other. */
    uint16_t local = s_snes->input1->currentState;
    uint16_t p1 = 0, p2 = 0;
    if (mp_exchange(local, &p1, &p2)) {
        s_snes->input1->currentState = p1;
        s_snes->input2->currentState = p2;
    }
}

bool snesrecomp_realframe_begin(void) {
    if (!platform_poll_events()) return false;
    recomp_input_update();
    snesrecomp_mp_update();   /* lockstep input exchange when a session is active */
    return true;
}

void snesrecomp_realframe_end(void) {
    if (!s_snes) return;
    snes_runFrame(s_snes);
    snes_setPixels(s_snes, s_pixel_buf);
    snesrecomp_capture_tick();
    { extern void romlog_note_frame(void); romlog_note_frame(); }
    platform_present_frame(s_pixel_buf);
    snesrecomp_output_audio();
    platform_frame_sync();
}

/* ---- Emulator controls (menu File -> New / Save / Load) ---- */

/* Hard reset — re-fills WRAM (0x55) and restarts the ROM from the reset vector.
 * In real-frame mode the next frame reboots the game. */
void snesrecomp_reset(void) {
    if (s_snes) snes_reset(s_snes, true);
}

/* Save the full machine state (LakeSnes save-state: CPU/PPU/APU/RAM/regs) to a
 * file. Captures the genuine ROM execution that real-frame mode runs. */
bool snesrecomp_save_state(const char *path) {
    if (!s_snes || !path) return false;
    uint8_t *buf = (uint8_t *)malloc(1 << 20);   /* 1 MB — ample for SNES state */
    if (!buf) return false;
    int size = snes_saveState(s_snes, buf);
    bool ok = false;
    FILE *f = fopen(path, "wb");
    if (f) { ok = (int)fwrite(buf, 1, (size_t)size, f) == size; fclose(f); }
    free(buf);
    if (ok) printf("smk: saved state -> %s (%d bytes)\n", path, size);
    else    fprintf(stderr, "smk: save state failed (%s)\n", path);
    return ok;
}

/* Load a previously saved machine state. Validated by LakeSnes (id/version/cart
 * must match); ignored if no/invalid file. */
bool snesrecomp_load_state(const char *path) {
    if (!s_snes || !path) return false;
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "smk: no save state at %s\n", path); return false; }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    bool ok = false;
    if (sz > 0) {
        uint8_t *buf = (uint8_t *)malloc((size_t)sz);
        if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz)
            ok = snes_loadState(s_snes, buf, (int)sz);
        free(buf);
    }
    fclose(f);
    if (ok) printf("smk: loaded state <- %s\n", path);
    else    fprintf(stderr, "smk: load state failed (%s) — wrong ROM or corrupt?\n", path);
    return ok;
}

/* FNV-1a hash of WRAM — for netplay desync detection / lockstep verification. */
uint32_t snesrecomp_wram_checksum(void) {
    if (!s_snes) return 0;
    uint32_t h = 2166136261u;
    for (int i = 0; i < 0x20000; i++) { h ^= s_snes->ram[i]; h *= 16777619u; }
    return h;
}

void snesrecomp_active_video_rect(int *x, int *y, int *w, int *h) {
    /* The PPU framebuffer (512x478) centers the active picture with black
     * overscan bands: ppu_putPixels places non-overscan content (224 lines,
     * doubled) at rows 16..463, leaving 16px black at top and 14px at bottom.
     * Return the active region so the platform can crop those bands. */
    *x = 0;
    *w = 512;
    if (s_snes && s_snes->ppu && s_snes->ppu->frameOverscan) {
        *y = 4;  *h = 470;   /* overscan frame — show ~full height */
    } else {
        *y = 16; *h = 448;   /* 224 active NTSC lines, 2x */
    }
}

void snesrecomp_trigger_vblank(void) {
    if (!s_snes) return;
    s_snes->inVblank = true;
    s_snes->inNmi = true;
}

const uint8_t *snesrecomp_get_framebuffer(void) {
    return s_pixel_buf;
}

void snesrecomp_dump_ppu(const char *filepath) {
    FILE *dbg = fopen(filepath, "w");
    if (!dbg) return;
    fprintf(dbg, "s_snes=%p\n", (void*)s_snes);
    if (!s_snes) { fclose(dbg); return; }
    Ppu *ppu = s_snes->ppu;
    fprintf(dbg, "ppu=%p\n", (void*)ppu);
    if (!ppu) { fclose(dbg); return; }
    fprintf(dbg, "forcedBlank=%d brightness=%d mode=%d evenFrame=%d\n",
           ppu->forcedBlank, ppu->brightness, ppu->mode, ppu->evenFrame);
    fprintf(dbg, "M7 matrix a=%d b=%d c=%d d=%d x=%d y=%d h=%d v=%d  startX=%d startY=%d sel=%d extBg=%d\n",
           ppu->m7matrix[0], ppu->m7matrix[1], ppu->m7matrix[2], ppu->m7matrix[3],
           ppu->m7matrix[4], ppu->m7matrix[5], ppu->m7matrix[6], ppu->m7matrix[7],
           ppu->m7startX, ppu->m7startY, ppu->m7largeField, ppu->m7extBg);
    fprintf(dbg, "layer mainScreenEnabled: %d %d %d %d %d\n",
           ppu->layer[0].mainScreenEnabled, ppu->layer[1].mainScreenEnabled,
           ppu->layer[2].mainScreenEnabled, ppu->layer[3].mainScreenEnabled,
           ppu->layer[4].mainScreenEnabled);
    fprintf(dbg, "BG tilemapAdr: %04X %04X %04X %04X\n",
           ppu->bgLayer[0].tilemapAdr, ppu->bgLayer[1].tilemapAdr,
           ppu->bgLayer[2].tilemapAdr, ppu->bgLayer[3].tilemapAdr);
    fprintf(dbg, "BG tileAdr: %04X %04X %04X %04X\n",
           ppu->bgLayer[0].tileAdr, ppu->bgLayer[1].tileAdr,
           ppu->bgLayer[2].tileAdr, ppu->bgLayer[3].tileAdr);
    /* Per-BG geometry + screen enables. Enough to explain "right tiles, wrong
     * place / wrong colours" without opening a debugger. */
    fprintf(dbg, "bg3priority=%d\n", ppu->bg3priority);
    for (int b = 0; b < 4; b++) {
        fprintf(dbg, "BG%d: tilemapAdr=$%04X tileAdr=$%04X hScroll=%d vScroll=%d "
                     "wider=%d higher=%d bigTiles=%d mosaic=%d "
                     "main=%d sub=%d mainWin=%d subWin=%d\n",
                b + 1,
                ppu->bgLayer[b].tilemapAdr, ppu->bgLayer[b].tileAdr,
                ppu->bgLayer[b].hScroll, ppu->bgLayer[b].vScroll,
                ppu->bgLayer[b].tilemapWider, ppu->bgLayer[b].tilemapHigher,
                ppu->bgLayer[b].bigTiles, ppu->bgLayer[b].mosaicEnabled,
                ppu->layer[b].mainScreenEnabled, ppu->layer[b].subScreenEnabled,
                ppu->layer[b].mainScreenWindowed, ppu->layer[b].subScreenWindowed);
    }
    /* First two BG3 tilemap rows — the toolbar strip lives here. */
    for (int row = 0; row < 3; row++) {
        fprintf(dbg, "BG3 map row %d ($%04X): ", row,
                (unsigned)(ppu->bgLayer[2].tilemapAdr + row * 32));
        for (int col = 0; col < 16; col++)
            fprintf(dbg, "%04X ",
                    ppu->vram[(ppu->bgLayer[2].tilemapAdr + row * 32 + col) & 0x7FFF]);
        fprintf(dbg, "\n");
    }
    fprintf(dbg, "CGRAM[0-7]: %04X %04X %04X %04X %04X %04X %04X %04X\n",
           ppu->cgram[0], ppu->cgram[1], ppu->cgram[2], ppu->cgram[3],
           ppu->cgram[4], ppu->cgram[5], ppu->cgram[6], ppu->cgram[7]);
    fprintf(dbg, "VRAM[0-7]: %04X %04X %04X %04X %04X %04X %04X %04X\n",
           ppu->vram[0], ppu->vram[1], ppu->vram[2], ppu->vram[3],
           ppu->vram[4], ppu->vram[5], ppu->vram[6], ppu->vram[7]);
    /* Dump VRAM at key tilemap addresses */
    fprintf(dbg, "VRAM[$1000-$1007]: %04X %04X %04X %04X %04X %04X %04X %04X\n",
           ppu->vram[0x1000], ppu->vram[0x1001], ppu->vram[0x1002], ppu->vram[0x1003],
           ppu->vram[0x1004], ppu->vram[0x1005], ppu->vram[0x1006], ppu->vram[0x1007]);
    fprintf(dbg, "VRAM[$1400-$1407]: %04X %04X %04X %04X %04X %04X %04X %04X\n",
           ppu->vram[0x1400], ppu->vram[0x1401], ppu->vram[0x1402], ppu->vram[0x1403],
           ppu->vram[0x1400+4], ppu->vram[0x1400+5], ppu->vram[0x1400+6], ppu->vram[0x1400+7]);
    fprintf(dbg, "VRAM[$C000-$C007]: %04X %04X %04X %04X %04X %04X %04X %04X\n",
           ppu->vram[0xC000&0x7FFF], ppu->vram[(0xC001)&0x7FFF], ppu->vram[(0xC002)&0x7FFF], ppu->vram[(0xC003)&0x7FFF],
           ppu->vram[(0xC004)&0x7FFF], ppu->vram[(0xC005)&0x7FFF], ppu->vram[(0xC006)&0x7FFF], ppu->vram[(0xC007)&0x7FFF]);
    /* VRAM size check */
    int vram_nonzero = 0;
    for (int i = 0; i < 0x8000; i++) {
        if (ppu->vram[i] != 0) vram_nonzero++;
    }
    fprintf(dbg, "VRAM total nonzero words: %d / 32768\n", vram_nonzero);
    /* VRAM heatmap: count nonzero words in each 1K-word block */
    fprintf(dbg, "VRAM heatmap (1K-word blocks, word addr):\n");
    for (int blk = 0; blk < 32; blk++) {
        int cnt = 0;
        for (int j = 0; j < 0x400; j++) {
            if (ppu->vram[blk * 0x400 + j] != 0) cnt++;
        }
        if (cnt > 0) {
            fprintf(dbg, "  $%04X-$%04X: %4d / 1024 nonzero\n",
                   blk * 0x400, blk * 0x400 + 0x3FF, cnt);
        }
    }
    /* OBJ settings */
    fprintf(dbg, "objSize=%d objTileAdr1=$%04X objTileAdr2=$%04X\n",
           ppu->objSize, ppu->objTileAdr1, ppu->objTileAdr2);
    /* OAM entries (first 16 sprites) */
    fprintf(dbg, "OAM (first 16 sprites):\n");
    for (int i = 0; i < 16; i++) {
        int idx = i * 2;
        uint16_t w0 = ppu->oam[idx];
        uint16_t w1 = ppu->oam[idx + 1];
        uint8_t x = w0 & 0xFF;
        uint8_t y = w0 >> 8;
        uint8_t tile = w1 & 0xFF;
        int nt = (w1 >> 8) & 1;
        int pal = (w1 >> 9) & 7;
        int pri = (w1 >> 12) & 3;
        int hf = (w1 >> 14) & 1;
        int vf = (w1 >> 15) & 1;
        /* High OAM: size + X bit 9 */
        int hi_byte = ppu->highOam[idx >> 3];
        int x9 = (hi_byte >> (idx & 7)) & 1;
        int sz = (hi_byte >> ((idx & 7) + 1)) & 1;
        fprintf(dbg, "  [%2d] x=%3d%s y=%3d tile=$%02X nt=%d pal=%d pri=%d hf=%d vf=%d sz=%d\n",
               i, x | (x9 << 8), x9 ? "+" : " ", y, tile, nt, pal, pri, hf, vf, sz);
    }
    /* CGRAM OBJ palette (entries 128-143 = OBJ palette 0) */
    for (int p = 0; p < 8; p++) {
        fprintf(dbg, "CGRAM OBJ pal %d (%d-%d): ", p, 128+p*16, 128+p*16+15);
        for (int i = 128+p*16; i < 128+p*16+16; i++) {
            fprintf(dbg, "%04X ", ppu->cgram[i]);
        }
        fprintf(dbg, "\n");
    }
    /* VRAM at sprite tile base ($4000) - first 16 words */
    fprintf(dbg, "VRAM[$4000-$400F]: ");
    for (int i = 0; i < 16; i++) {
        fprintf(dbg, "%04X ", ppu->vram[0x4000 + i]);
    }
    fprintf(dbg, "\n");
    /* VRAM at DMA'd sprite tile locations (per slot) */
    {
        static const uint16_t slot_vram[] = {0x5800,0x5840,0x5880,0x58C0,0x5C00,0x5C40,0x5C80,0x5CC0};
        for (int s = 0; s < 8; s++) {
            uint16_t base = slot_vram[s];
            int nz = 0;
            for (int w = 0; w < 16; w++) {
                if (ppu->vram[base + w] != 0) nz++;
            }
            fprintf(dbg, "VRAM[$%04X] slot%d: %d/16 nonzero", base, s, nz);
            if (nz > 0) {
                fprintf(dbg, " first4: %04X %04X %04X %04X",
                       ppu->vram[base], ppu->vram[base+1], ppu->vram[base+2], ppu->vram[base+3]);
            }
            fprintf(dbg, "\n");
        }
    }
    /* WRAM OAM staging buffer at $0200 (first 16 bytes) */
    fprintf(dbg, "WRAM[$0200-$020F]: ");
    for (int i = 0; i < 16; i++) {
        fprintf(dbg, "%02X ", s_snes->ram[0x0200 + i]);
    }
    fprintf(dbg, "\n");
    /* WRAM OAM "PUSH START" region at $03D0 (48 bytes = 12 sprites) */
    fprintf(dbg, "WRAM[$03D0-$03FF]: ");
    for (int i = 0; i < 48; i++) {
        fprintf(dbg, "%02X ", s_snes->ram[0x03D0 + i]);
    }
    fprintf(dbg, "\n");
    /* WRAM OAM high table at $0400 (32 bytes) */
    fprintf(dbg, "WRAM[$0400-$041F]: ");
    for (int i = 0; i < 32; i++) {
        fprintf(dbg, "%02X ", s_snes->ram[0x0400 + i]);
    }
    fprintf(dbg, "\n");
    /* PPU OAM entries 116-127 */
    fprintf(dbg, "OAM (sprites 116-127):\n");
    for (int i = 116; i < 128; i++) {
        int idx = i * 2;
        uint16_t w0 = ppu->oam[idx];
        uint16_t w1 = ppu->oam[idx + 1];
        uint8_t x = w0 & 0xFF;
        uint8_t y = w0 >> 8;
        uint8_t tile = w1 & 0xFF;
        int nt = (w1 >> 8) & 1;
        int pal = (w1 >> 9) & 7;
        int pri = (w1 >> 12) & 3;
        int hf = (w1 >> 14) & 1;
        int vf = (w1 >> 15) & 1;
        int hi_byte = ppu->highOam[idx >> 3];
        int x9 = (hi_byte >> (idx & 7)) & 1;
        int sz = (hi_byte >> ((idx & 7) + 1)) & 1;
        fprintf(dbg, "  [%3d] x=%3d%s y=%3d tile=$%02X nt=%d pal=%d pri=%d hf=%d vf=%d sz=%d\n",
               i, x | (x9 << 8), x9 ? "+" : " ", y, tile, nt, pal, pri, hf, vf, sz);
    }
    /* pixelBuffer check */
    int pb_nonzero = 0;
    for (int i = 0; i < 512 * 2 * 239 * 4; i += 101) {
        if (ppu->pixelBuffer[i] != 0) pb_nonzero++;
    }
    fprintf(dbg, "pixelBuffer nonzero: %d\n", pb_nonzero);
    int sb_nonzero = 0;
    for (int i = 0; i < 512 * 478 * 4; i += 101) {
        if (s_pixel_buf[i] != 0) sb_nonzero++;
    }
    fprintf(dbg, "s_pixel_buf nonzero: %d\n", sb_nonzero);
    fclose(dbg);

    /* Save BMP screenshot alongside the PPU dump */
    {
        /* Build BMP path from filepath: replace extension with .bmp */
        char bmp_path[512];
        strncpy(bmp_path, filepath, sizeof(bmp_path) - 1);
        bmp_path[sizeof(bmp_path) - 1] = '\0';
        char *dot = strrchr(bmp_path, '.');
        if (dot) strcpy(dot, ".bmp");
        else strcat(bmp_path, ".bmp");

        /* SNES renders 256x224 (or 512x224 in hi-res, but PPU buffer is 512 wide).
         * s_pixel_buf is 512x478x4 (RGBX). We save the left 256 pixels of 224 lines. */
        int w = 256, h = 224;
        FILE *bmp = fopen(bmp_path, "wb");
        if (bmp) {
            /* BMP header (54 bytes) */
            int row_stride = w * 3;
            int pad = (4 - (row_stride % 4)) % 4;
            int data_size = (row_stride + pad) * h;
            int file_size = 54 + data_size;
            uint8_t hdr[54];
            memset(hdr, 0, 54);
            hdr[0] = 'B'; hdr[1] = 'M';
            hdr[2] = file_size & 0xFF; hdr[3] = (file_size >> 8) & 0xFF;
            hdr[4] = (file_size >> 16) & 0xFF; hdr[5] = (file_size >> 24) & 0xFF;
            hdr[10] = 54; /* pixel data offset */
            hdr[14] = 40; /* DIB header size */
            hdr[18] = w & 0xFF; hdr[19] = (w >> 8) & 0xFF;
            hdr[22] = h & 0xFF; hdr[23] = (h >> 8) & 0xFF;
            hdr[26] = 1; /* planes */
            hdr[28] = 24; /* bits per pixel */
            hdr[34] = data_size & 0xFF; hdr[35] = (data_size >> 8) & 0xFF;
            hdr[36] = (data_size >> 16) & 0xFF; hdr[37] = (data_size >> 24) & 0xFF;
            fwrite(hdr, 1, 54, bmp);

            /* BMP stores bottom-up, BGR. */
            uint8_t pad_bytes[3] = {0, 0, 0};
            for (int y = h - 1; y >= 0; y--) {
                for (int x = 0; x < w; x++) {
                    int idx = y * 2048 + x * 8;
                    uint8_t bgr[3];
                    bgr[0] = s_pixel_buf[idx + 1]; /* B */
                    bgr[1] = s_pixel_buf[idx + 2]; /* G */
                    bgr[2] = s_pixel_buf[idx + 3]; /* R */
                    fwrite(bgr, 1, 3, bmp);
                }
                if (pad > 0) fwrite(pad_bytes, 1, pad, bmp);
            }
            fclose(bmp);
        }
    }
}

void snesrecomp_shutdown(void) {
    mp_shutdown();
    platform_shutdown();

    if (s_snes) {
        snes_free(s_snes);
        s_snes = NULL;
    }

    printf("snesrecomp: shutdown complete\n");
}
