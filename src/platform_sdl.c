/*
 * SDL2 platform layer — window, renderer, audio output, frame timing,
 * F12 screenshot with toast notification.
 */

#include "snesrecomp/platform.h"
#include "snesrecomp/menu_overlay.h"
#include "snesrecomp/input.h"
#include "snesrecomp/snesrecomp.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stb_image_write.h"

#ifdef SNESRECOMP_HAS_TTF
#include <SDL_ttf.h>
#endif

static SDL_Window   *s_window   = NULL;
static SDL_Renderer *s_renderer = NULL;
static SDL_Texture  *s_texture  = NULL;
static SDL_AudioDeviceID s_audio_dev = 0;
static int           s_cur_scale  = 0;   /* tracks live window-scale changes */
static int           s_cur_filter = -1;  /* tracks live texture-filter changes */

/* Headless mode: no window, renderer or audio device, no 60 Hz pacing. Frames
 * still run; screenshots come straight from the PPU framebuffer and --record
 * pipes the same pixels to ffmpeg. Works over RDP without taking over a screen. */
static bool          s_headless    = false;
static const char   *s_record_path = NULL;
static FILE         *s_record_pipe = NULL;
static int           s_rec_w = 0, s_rec_h = 0;

/* (Re)create the streaming game texture with the given filter (0=nearest,
 * 1=linear). Called at init and when the menu changes the filter. */
static void recreate_texture(int filter) {
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, filter ? "1" : "0");
    if (s_texture) SDL_DestroyTexture(s_texture);
    s_texture = SDL_CreateTexture(s_renderer,
        SDL_PIXELFORMAT_RGBX8888, SDL_TEXTUREACCESS_STREAMING,
        SNES_RENDER_WIDTH, SNES_RENDER_HEIGHT);
    s_cur_filter = filter;
}

/* Screenshot state */
static int  s_screenshot_counter = 0;
static bool s_screenshot_requested = false;

/* Toast notification state */
static char         s_toast_msg[256] = {0};
static Uint32       s_toast_start = 0;
static SDL_Texture *s_toast_tex = NULL;
static int          s_toast_w = 0;
static int          s_toast_h = 0;
#define TOAST_DURATION_MS  2500
#define TOAST_FADE_MS       500
#define TOAST_PADDING       8

#ifdef SNESRECOMP_HAS_TTF
static TTF_Font *s_font = NULL;
#endif

/* Frame pacing: NTSC (60.098 Hz) until the cartridge says otherwise. */
static double s_frame_rate = 60.098;
static double s_next_frame; /* when the next frame is due, in counter ticks */

/* Audio: 32040 Hz stereo, with about AUDIO_TARGET sample frames waiting. */
#define AUDIO_RATE   32040
#define AUDIO_TARGET (AUDIO_RATE * 64 / 1000) /* 64 ms */
#define AUDIO_LIMIT  (AUDIO_RATE / 4)         /* 250 ms: never lag more */
#define AUDIO_NUDGE  0.015                    /* max. rate correction */

void platform_set_frame_rate(double hz) { s_frame_rate = hz; }

static void show_toast(const char *msg) {
    snprintf(s_toast_msg, sizeof(s_toast_msg), "%s", msg);
    s_toast_start = SDL_GetTicks();

    /* Destroy previous toast texture */
    if (s_toast_tex) {
        SDL_DestroyTexture(s_toast_tex);
        s_toast_tex = NULL;
    }

#ifdef SNESRECOMP_HAS_TTF
    if (s_font && s_renderer) {
        SDL_Color white = {255, 255, 255, 255};
        SDL_Surface *surf = TTF_RenderText_Blended(s_font, msg, white);
        if (surf) {
            s_toast_tex = SDL_CreateTextureFromSurface(s_renderer, surf);
            s_toast_w = surf->w;
            s_toast_h = surf->h;
            SDL_FreeSurface(surf);
            SDL_SetTextureBlendMode(s_toast_tex, SDL_BLENDMODE_BLEND);
        }
    }
#endif
}

static void take_screenshot(void) {
    int w, h;
    SDL_GetRendererOutputSize(s_renderer, &w, &h);

    uint8_t *pixels = (uint8_t *)malloc(w * h * 4);
    if (!pixels) return;

    if (SDL_RenderReadPixels(s_renderer, NULL, SDL_PIXELFORMAT_RGBA32,
                             pixels, w * 4) == 0) {
        char filename[512];
        snprintf(filename, sizeof(filename), "screenshot_%04d.png",
                 s_screenshot_counter++);
        stbi_write_png(filename, w, h, 4, pixels, w * 4);
        printf("Screenshot saved: %s\n", filename);
        fflush(stdout);
        show_toast(filename);
    }
    free(pixels);
}

static void draw_toast(void) {
    if (s_toast_msg[0] == '\0') return;

    Uint32 elapsed = SDL_GetTicks() - s_toast_start;
    if (elapsed >= TOAST_DURATION_MS) {
        s_toast_msg[0] = '\0';
        if (s_toast_tex) {
            SDL_DestroyTexture(s_toast_tex);
            s_toast_tex = NULL;
        }
        return;
    }

    /* Compute alpha (fade out in last TOAST_FADE_MS) */
    float alpha = 1.0f;
    if (elapsed > TOAST_DURATION_MS - TOAST_FADE_MS) {
        alpha = (float)(TOAST_DURATION_MS - elapsed) / (float)TOAST_FADE_MS;
    }

    int win_w, win_h;
    SDL_GetRendererOutputSize(s_renderer, &win_w, &win_h);

    SDL_SetRenderDrawBlendMode(s_renderer, SDL_BLENDMODE_BLEND);

    if (s_toast_tex) {
        /* Draw background box */
        int box_w = s_toast_w + TOAST_PADDING * 2;
        int box_h = s_toast_h + TOAST_PADDING * 2;
        int box_x = win_w - box_w - TOAST_PADDING;
        int box_y = win_h - box_h - TOAST_PADDING;

        SDL_Rect bg = { box_x, box_y, box_w, box_h };
        SDL_SetRenderDrawColor(s_renderer, 0, 0, 0, (Uint8)(180 * alpha));
        SDL_RenderFillRect(s_renderer, &bg);

        /* Draw text */
        SDL_Rect dst = { box_x + TOAST_PADDING, box_y + TOAST_PADDING,
                         s_toast_w, s_toast_h };
        SDL_SetTextureAlphaMod(s_toast_tex, (Uint8)(255 * alpha));
        SDL_RenderCopy(s_renderer, s_toast_tex, NULL, &dst);
    } else {
        /* Fallback: no TTF — draw a simple bar */
        int bar_h = 20;
        SDL_Rect bar = { 0, win_h - bar_h, win_w, bar_h };
        SDL_SetRenderDrawColor(s_renderer, 40, 40, 40, (Uint8)(200 * alpha));
        SDL_RenderFillRect(s_renderer, &bar);
    }
}

void platform_set_headless(const char *record_path) {
    s_headless = true;
    s_record_path = record_path;
}

bool platform_is_headless(void) { return s_headless; }

/* Active picture (overscan cropped) from the PPU buffer: bytes are X,B,G,R. */
static void headless_capture(const uint8_t *fb) {
    int rx, ry, rw, rh;
    snesrecomp_active_video_rect(&rx, &ry, &rw, &rh);
    const uint8_t *src = fb + (size_t)ry * SNES_RENDER_WIDTH * 4 + rx * 4;

    if (s_screenshot_requested) {
        s_screenshot_requested = false;
        uint8_t *rgba = (uint8_t *)malloc((size_t)rw * rh * 4);
        if (rgba) {
            for (int y = 0; y < rh; y++)
                for (int x = 0; x < rw; x++) {
                    const uint8_t *p = src + ((size_t)y * SNES_RENDER_WIDTH + x) * 4;
                    uint8_t *q = rgba + ((size_t)y * rw + x) * 4;
                    q[0] = p[3]; q[1] = p[2]; q[2] = p[1]; q[3] = 255;
                }
            char filename[64];
            snprintf(filename, sizeof(filename), "screenshot_%04d.png", s_screenshot_counter++);
            stbi_write_png(filename, rw, rh, 4, rgba, rw * 4);
            printf("Screenshot saved: %s\n", filename);
            fflush(stdout);
            free(rgba);
        }
    }

    if (!s_record_path) return;
    if (!s_record_pipe) {
        /* ponytail: frame size fixed by the first frame; a later overscan switch
         * is cropped/padded to it rather than restarting the encoder. */
        s_rec_w = rw; s_rec_h = rh;
        char cmd[1024];
        snprintf(cmd, sizeof(cmd),
            "ffmpeg -y -loglevel error -f rawvideo -pix_fmt abgr -s %dx%d -r 60.098 -i - "
            "-c:v libx264 -pix_fmt yuv420p \"%s\"", s_rec_w, s_rec_h, s_record_path);
#ifdef _WIN32
        s_record_pipe = _popen(cmd, "wb");
#else
        s_record_pipe = popen(cmd, "w");
#endif
        if (!s_record_pipe) {
            fprintf(stderr, "platform: could not start ffmpeg for --record (is it on PATH?)\n");
            s_record_path = NULL;
            return;
        }
    }
    static uint8_t blank[SNES_RENDER_WIDTH * 4];
    for (int y = 0; y < s_rec_h; y++)
        fwrite(y < rh ? src + (size_t)y * SNES_RENDER_WIDTH * 4 : blank, 1, (size_t)s_rec_w * 4, s_record_pipe);
}

bool platform_init(const char *window_title, int scale) {
    if (scale < 1) scale = 1;
    if (scale > 8) scale = 8;

    /* The buffer is 478 lines but only 448 of them are picture; sizing the
     * window for the whole buffer left the picture stretched to fill it. */
    int win_w = SNES_RENDER_WIDTH * scale / 2;
    int win_h = 448 * scale / 2;

    if (s_headless) {
        if (SDL_Init(SDL_INIT_TIMER | SDL_INIT_EVENTS) != 0) {
            fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
            return false;
        }
        menu_overlay_init(NULL, NULL);   /* disables the menu */
        printf("platform: headless%s%s\n",s_record_path ? ", recording to " : "",
               s_record_path ? s_record_path : "");
        return true;
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return false;
    }

#ifdef SNESRECOMP_HAS_TTF
    if (TTF_Init() == 0) {
        /* Try common Windows system font paths */
        const char *font_paths[] = {
            "C:/Windows/Fonts/segoeui.ttf",
            "C:/Windows/Fonts/arial.ttf",
            "C:/Windows/Fonts/consola.ttf",
            NULL
        };
        for (int i = 0; font_paths[i] && !s_font; i++) {
            s_font = TTF_OpenFont(font_paths[i], 14);
        }
    }
#endif

    s_window = SDL_CreateWindow(
        window_title ? window_title : "snesrecomp",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        win_w, win_h,
        SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE
    );
    if (!s_window) {
        fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return false;
    }

    s_renderer = SDL_CreateRenderer(s_window, -1,
        SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!s_renderer) {
        fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(s_window);
        SDL_Quit();
        return false;
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");

    s_texture = SDL_CreateTexture(s_renderer,
        SDL_PIXELFORMAT_RGBX8888,
        SDL_TEXTUREACCESS_STREAMING,
        SNES_RENDER_WIDTH, SNES_RENDER_HEIGHT);
    if (!s_texture) {
        fprintf(stderr, "SDL_CreateTexture failed: %s\n", SDL_GetError());
        SDL_DestroyRenderer(s_renderer);
        SDL_DestroyWindow(s_window);
        SDL_Quit();
        return false;
    }

    /* Initialize audio */
    SDL_AudioSpec want, have;
    SDL_memset(&want, 0, sizeof(want));
    want.freq = AUDIO_RATE;
    want.format = AUDIO_S16;
    want.channels = 2;
    want.samples = 1024;
    want.callback = NULL;

    s_audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (s_audio_dev > 0) {
        SDL_PauseAudioDevice(s_audio_dev, 0);
    } else {
        fprintf(stderr, "platform: no audio: %s\n", SDL_GetError());
    }

    SDL_SetRenderDrawColor(s_renderer, 0, 0, 0, 255);
    SDL_RenderClear(s_renderer);
    SDL_RenderPresent(s_renderer);

    s_cur_scale  = scale;
    s_cur_filter = 1;

    /* ImGui menu overlay (no-op in headless/scripted runs). Apply any persisted
     * scale/filter from its loaded config. */
    menu_overlay_init(s_window, s_renderer);
    if (menu_overlay_get_scale() != s_cur_scale) {
        s_cur_scale = menu_overlay_get_scale();
        SDL_SetWindowSize(s_window, SNES_RENDER_WIDTH * s_cur_scale / 2,
                                    SNES_RENDER_HEIGHT * s_cur_scale / 2);
    }
    if (menu_overlay_get_filter() != s_cur_filter) recreate_texture(menu_overlay_get_filter());

    s_next_frame = (double)SDL_GetPerformanceCounter();
    return true;
}

/* SNESRECOMP_GLITCH_DUMP=<prefix>: catch a single frame that flashes.
 * A glitch that lasts one frame is too quick to photograph by hand, but it
 * has a shape a program can see: the picture changes a lot, and the frame
 * after it changes back to where it was. When that happens the three frames
 * are written out, so the one in the middle can be compared with its
 * neighbours. A handful of incidents is plenty; after that it stops. */
#if defined(__GLIBC__) && !defined(_WIN32)
#include <execinfo.h>
#define GLITCH_TRACE 1
#endif

static void glitch_watch(const uint8_t *fb, int rx, int ry, int w, int h) {
    static int on = -1, saved, n;
#ifdef GLITCH_TRACE
    /* Who drove this frame: with the C stack of each of the three frames
     * kept, the one in the middle says which routine was busy when the
     * half-built picture went out. Only where backtrace() exists. */
    static void *trace[3][24];
    static int trace_n[3];
#endif
    static uint8_t *keep[3];
    static size_t bytes;
    if (on < 0) {
        const char *pfx = getenv("SNESRECOMP_GLITCH_DUMP");
        on = pfx && *pfx;
    }
    if (!on || !fb || saved >= 8) return;
    size_t need = (size_t)w * h * 4;
    if (need != bytes) {                       /* first frame, or a size change */
        for (int i = 0; i < 3; i++) { free(keep[i]); keep[i] = malloc(need); }
        bytes = need; n = 0;
    }
    if (!keep[0] || !keep[1] || !keep[2]) return;
#ifdef GLITCH_TRACE
    if (getenv("SNESRECOMP_GLITCH_DEBUG")) trace_n[n % 3] = backtrace(trace[n % 3], 24);
#endif
    /* A ring of hashes, to say whether the odd frame is one we have shown
     * before -- a picture from the past coming back -- or a new mixture. */
    static uint32_t ring[300]; static unsigned long ring_n;
    {
        uint32_t hh = 2166136261u;
        for (int y = 0; y < h; y++) {
            const uint8_t *row = fb + (size_t)(ry + y) * SNES_RENDER_WIDTH * 4 + (size_t)rx * 4;
            for (int x = 0; x < w * 4; x++) { hh ^= row[x]; hh *= 16777619u; }
        }
        ring[ring_n % 300] = hh; ring_n++;
    }
    /* The sprite table of each of the three frames: a picture that misses
     * sprites tells us whether the table was half-filled at that moment. */
    static uint8_t oam[3][544];
    snesrecomp_copy_oam(oam[n % 3]);
    if (getenv("SNESRECOMP_GLITCH_DEBUG"))
        fprintf(stderr, "[PRES] sprites=%02X%02X%02X%02X\n",
                oam[n % 3][0], oam[n % 3][1], oam[n % 3][2], oam[n % 3][3]);
    static uint8_t *vram[3];
    if (!vram[0]) for (int i = 0; i < 3; i++) vram[i] = malloc(0x10000);
    if (vram[n % 3]) snesrecomp_copy_vram(vram[n % 3]);
    static char ppu_state[3][160];
    snesrecomp_ppu_state(ppu_state[n % 3], sizeof ppu_state[0]);
    uint8_t *cur = keep[n % 3];
    for (int y = 0; y < h; y++)
        memcpy(cur + (size_t)y * w * 4,
               fb + (size_t)(ry + y) * SNES_RENDER_WIDTH * 4 + (size_t)rx * 4, (size_t)w * 4);
    n++;
    if (n < 3) return;
    const uint8_t *a = keep[(n - 3) % 3], *b = keep[(n - 2) % 3], *c = keep[(n - 1) % 3];
    long ab = 0, bc = 0, ac = 0;
    for (size_t i = 0; i < bytes; i += 4) {
        ab += memcmp(a + i, b + i, 4) != 0;
        bc += memcmp(b + i, c + i, 4) != 0;
        ac += memcmp(a + i, c + i, 4) != 0;
    }
    if (getenv("SNESRECOMP_GLITCH_DEBUG") && (n % 60) == 0)
        fprintf(stderr, "glitchwatch: frame %d ab=%ld bc=%ld ac=%ld\n", n, ab, bc, ac);
    static long T = -1;
    if (T < 0) { const char *e = getenv("SNESRECOMP_GLITCH_T"); T = e ? atol(e) : 400; }
    if (ab > T && bc > T && ac * 4 < ab) {     /* b flashed and then went back */
        const char *pfx = getenv("SNESRECOMP_GLITCH_DUMP");
        const uint8_t *trio[3] = { a, b, c };
        const char *tag[3] = { "voor", "glitch", "na" };
        uint8_t *rgba = malloc(bytes);
        if (rgba) {
            for (int k = 0; k < 3; k++) {
                for (size_t i = 0; i < bytes; i += 4) {
                    rgba[i + 0] = trio[k][i + 3]; rgba[i + 1] = trio[k][i + 2];
                    rgba[i + 2] = trio[k][i + 1]; rgba[i + 3] = 255;
                }
                char name[256];
                snprintf(name, sizeof name, "%s%02d_%s.png", pfx, saved, tag[k]);
                stbi_write_png(name, w, h, 4, rgba, w * 4);
            }
            free(rgba);
        }
        {
            uint32_t want = ring[(ring_n - 2) % 300];
            long back = -1;
            for (unsigned long i = 3; i < 300 && i < ring_n; i++)
                if (ring[(ring_n - 1 - i) % 300] == want) { back = (long)i; break; }
            {
            char name[256]; const char *pfx2 = getenv("SNESRECOMP_GLITCH_DUMP");
            const char *tag3[3] = { "voor", "glitch", "na" };
            for (int k = 0; k < 3; k++) {
                char vn[256];
                snprintf(vn, sizeof vn, "%s%02d_%s.vram", pfx2, saved, tag3[k]);
                FILE *vf = fopen(vn, "wb");
                if (vf && vram[(n - 3 + k) % 3]) {
                    fwrite(vram[(n - 3 + k) % 3], 1, 0x10000, vf);
                }
                if (vf) fclose(vf);
            }
            snprintf(name, sizeof name, "%s%02d_oam.txt", pfx2, saved);
            FILE *o = fopen(name, "w");
            if (o) {
                const char *tag2[3] = { "voor", "glitch", "na" };
                for (int k = 0; k < 3; k++) {
                    fprintf(o, "%s %s ", tag2[k], ppu_state[(n - 3 + k) % 3]);
                    for (int i = 0; i < 544; i++) fprintf(o, "%02X", oam[(n - 3 + k) % 3][i]);
                    fprintf(o, "\n");
                }
                fclose(o);
            }
        }
        fprintf(stderr, "glitch: frame %lu flashed (%ld pixels, %ld back); "
                    "the odd picture %s\n", ring_n - 2, ab, ac,
                    back < 0 ? "is new" : "was shown before");
            if (back >= 0) fprintf(stderr, "glitch: the same picture was %ld frames earlier\n", back);
        }
#ifdef GLITCH_TRACE
        if (trace_n[(n - 2) % 3] > 0) {
            fprintf(stderr, "glitch: the frame was driven from:\n");
            backtrace_symbols_fd(trace[(n - 2) % 3], trace_n[(n - 2) % 3], 2);
        }
#endif
        saved++;
        n = 0;                                  /* start over, do not re-report */
    }
}

/* SNESRECOMP_FRAME_LOG=<file>: one line per frame that reaches the screen --
 * a hash of the picture, where it was put, how tall the menu bar was, and how
 * long since the frame before it. A flicker shows up in such a list without
 * anyone having to describe it: a picture that alternates between two hashes,
 * a rectangle that changes size, or frames that arrive unevenly. */
static void frame_log(const uint8_t *fb, int rx, int ry, int w, int h,
                      const SDL_Rect *dst, int menu_h) {
    static int on = -1;
    static FILE *f;
    static Uint64 prev;
    static unsigned long n;
    if (on < 0) {
        const char *path = getenv("SNESRECOMP_FRAME_LOG");
        on = path && *path;
        if (on) {
            f = fopen(path, "w");
            if (f) fprintf(f, "frame hash source rect menubar ms\n");
        }
    }
    if (!on || !f || !fb) return;
    uint32_t hash = 2166136261u;                 /* FNV-1a over the picture */
    for (int y = 0; y < h; y++) {
        const uint8_t *row = fb + (size_t)(ry + y) * SNES_RENDER_WIDTH * 4 + (size_t)rx * 4;
        for (int x = 0; x < w * 4; x++) { hash ^= row[x]; hash *= 16777619u; }
    }
    Uint64 now = SDL_GetPerformanceCounter();
    double ms = prev ? (double)(now - prev) * 1000.0 / (double)SDL_GetPerformanceFrequency() : 0.0;
    prev = now;
    uint8_t head[544]; snesrecomp_copy_oam(head);
    fprintf(f, "oam=%02X%02X%02X%02X ", head[0], head[1], head[2], head[3]);
    fprintf(f, "%lu %08X %d,%d,%dx%d %d,%d,%dx%d %d %.2f\n", ++n, hash,
            rx, ry, w, h, dst->x, dst->y, dst->w, dst->h, menu_h, ms);
    if ((n % 60) == 0) fflush(f);
}

void platform_present_frame(const uint8_t *framebuffer) {
    if (s_headless && framebuffer) {
        int hx, hy, hw, hh;
        snesrecomp_active_video_rect(&hx, &hy, &hw, &hh);
        glitch_watch(framebuffer, hx, hy, hw, hh);   /* works in a test run too */
        headless_capture(framebuffer);
        return;
    }
    if (!s_texture || !framebuffer) return;

    /* Apply live graphics-setting changes from the menu. */
    /* Once, when the menu bar's height is known: make the window exactly as
     * tall as the picture plus the bar, so the scale comes out even. */
    static bool s_sized_to_picture = false;
    if (!s_sized_to_picture && s_window) {
        int ax, ay, aw, ah;
        snesrecomp_active_video_rect(&ax, &ay, &aw, &ah);
        s_sized_to_picture = true;
        SDL_SetWindowSize(s_window, aw * s_cur_scale / 2,
                          ah * s_cur_scale / 2 + menu_overlay_get_menubar_height());
    }
    int want_scale = menu_overlay_get_scale();
    if (want_scale != s_cur_scale) {
        /* Size the window for the picture that is actually shown (the 448
         * active lines, not the 478-line buffer with its black bands) plus
         * the menu bar, so the default window needs no stretching at all. */
        int ax, ay, aw, ah;
        snesrecomp_active_video_rect(&ax, &ay, &aw, &ah);
        s_cur_scale = want_scale;
        SDL_SetWindowSize(s_window, aw * s_cur_scale / 2,
                          ah * s_cur_scale / 2 + menu_overlay_get_menubar_height());
    }
    int want_filter = menu_overlay_get_filter();
    if (want_filter != s_cur_filter) recreate_texture(want_filter);

    SDL_UpdateTexture(s_texture, NULL, framebuffer,
                      SNES_RENDER_WIDTH * 4);

    /* Crop the PPU's black overscan bands (the active picture is centred in the
     * 478-tall buffer), and place the game below the menu bar so the menu never
     * covers the top-of-screen HUD (lap timer/position). */
    int rx, ry, rw, rh;
    snesrecomp_active_video_rect(&rx, &ry, &rw, &rh);
    SDL_Rect src = { rx, ry, rw, rh };
    int menu_h = menu_overlay_get_menubar_height();
    int out_w = 0, out_h = 0;
    SDL_GetRendererOutputSize(s_renderer, &out_w, &out_h);
    /* Fit the picture into what is left under the menu bar without changing
     * its shape. Filling the window stretched it unevenly -- 1.5x across and
     * 1.558x down on a three-scale window -- so rows landed on the screen in
     * a pattern that shifted as the picture moved, which reads as a shimmer
     * over the whole screen. Equal scaling in both directions, centred, with
     * black beside or above it where the window does not divide evenly. */
    SDL_Rect dst;
    {
        int avail_h = out_h - menu_h;
        if (avail_h < 1) avail_h = 1;
        int w = out_w, h = (int)((double)out_w * rh / rw + 0.5);
        if (h > avail_h) { h = avail_h; w = (int)((double)avail_h * rw / rh + 0.5); }
        dst.w = w; dst.h = h;
        dst.x = (out_w - w) / 2;
        dst.y = menu_h + (avail_h - h) / 2;
    }

    /* Clear to the menu-bar colour so the strip above the game (which the ImGui
     * menu bar doesn't fully paint) blends with the menu instead of showing
     * black. Falls back to black when the menu is disabled. */
    int br = 0, bg = 0, bb = 0;
    if (menu_h > 0) menu_overlay_get_bar_color(&br, &bg, &bb);
    SDL_SetRenderDrawColor(s_renderer, (Uint8)br, (Uint8)bg, (Uint8)bb, 255);
    SDL_RenderClear(s_renderer);
    SDL_RenderCopy(s_renderer, s_texture, &src, &dst);
    menu_overlay_render(s_renderer);   /* ImGui menu on top (no-op when disabled) */
    draw_toast();                      /* screenshot toast above everything */
    SDL_SetRenderDrawColor(s_renderer, 0, 0, 0, 255);   /* restore */
    frame_log(framebuffer, rx, ry, rw, rh, &dst, menu_h);
    glitch_watch(framebuffer, rx, ry, rw, rh);
    SDL_RenderPresent(s_renderer);

    /* Take screenshot after present */
    if (s_screenshot_requested) {
        s_screenshot_requested = false;
        take_screenshot();
    }
}

/* SNESRECOMP_AUDIO_LOG=1: every 300 frames, the frame rate, how far the sound
 * lags (what is waiting to be played) and how often it ran dry or was cut. */
static void audio_log(int queued, bool dry, bool cut, int produced) {
    static long made;
    static int on = -1, n, drys, cuts, lo = 1 << 30, hi;
    static double sum;
    static uint64_t t0;
    if (on < 0) { on = getenv("SNESRECOMP_AUDIO_LOG") != NULL; t0 = SDL_GetPerformanceCounter(); }
    if (!on) return;
    made += produced;
    sum += queued; drys += dry; cuts += cut;
    if (queued < lo) lo = queued;
    if (queued > hi) hi = queued;
    if (++n % 300) return;
    uint64_t t = SDL_GetPerformanceCounter();
    double secs = (double)(t - t0) / (double)SDL_GetPerformanceFrequency();
    double ms = 1000.0 / AUDIO_RATE;
    fprintf(stderr, "audio: frame %d, %.2f frames/s, delay %.0f ms (%.0f-%.0f), "
            "ran dry %d, cut %d, %.1f samples/frame\n", n, 300.0 / secs, sum / 300 * ms, lo * ms, hi * ms,
            drys, cuts, made / 300.0);
    made = 0;
    t0 = t; sum = 0; lo = 1 << 30; hi = 0; drys = cuts = 0;
}

/* Queue one frame of sound. The game and the sound card run on different
 * clocks, so the sound is stretched or squeezed a little (normally a small
 * fraction of a percent, never more than AUDIO_NUDGE) to keep the amount
 * waiting, which is the delay you hear, near AUDIO_TARGET. */
void platform_queue_audio(const int16_t *samples, int sample_count) {
    if (s_audio_dev == 0 || !samples || sample_count <= 0) return;

    static int16_t out[2048 * 2];
    static double carry;
    static double level = AUDIO_TARGET; /* smoothed amount waiting */
    int queued = (int)(SDL_GetQueuedAudioSize(s_audio_dev) / (2 * sizeof(int16_t)));
    bool cut = queued > AUDIO_LIMIT;
    audio_log(queued, queued == 0, cut, sample_count);
    if (cut) {
        SDL_ClearQueuedAudio(s_audio_dev);
        queued = 0;
    }
    if (queued == 0) { /* start, or ran dry: leave room before the next gap */
        memset(out, 0, sizeof(out));
        for (int left = AUDIO_TARGET; left > 0; left -= 2048)
            SDL_QueueAudio(s_audio_dev, out,
                           (uint32_t)((left < 2048 ? left : 2048) * 2 * sizeof(int16_t)));
        queued = AUDIO_TARGET;
        level = AUDIO_TARGET;
    }

    level += (queued - level) * 0.05; /* the card takes it in large blocks */
    double nudge = (AUDIO_TARGET - level) / AUDIO_TARGET * 0.01;
    if (nudge > AUDIO_NUDGE) nudge = AUDIO_NUDGE;
    if (nudge < -AUDIO_NUDGE) nudge = -AUDIO_NUDGE;
    carry += sample_count * (1.0 + nudge);
    int n = (int)carry;
    carry -= n;
    if (n > 2048) n = 2048;

    float vol = menu_overlay_get_volume();   /* 1.0 when menu disabled */
    if (vol > 0.999f) vol = 1.0f;
    double step = (double)sample_count / n;
    for (int i = 0; i < n; i++) {
        double at = i * step;
        int a = (int)at;
        int b = a + 1 < sample_count ? a + 1 : a;
        double t = at - a;
        for (int c = 0; c < 2; c++) {
            double v = samples[a * 2 + c] + (samples[b * 2 + c] - samples[a * 2 + c]) * t;
            out[i * 2 + c] = (int16_t)(v * vol);
        }
    }
    SDL_QueueAudio(s_audio_dev, out, (uint32_t)(n * 2 * sizeof(int16_t)));
}

/* Mouse motion accumulator (defined in input.c) */
extern void recomp_input_accumulate_mouse(int dx, int dy);

bool platform_poll_events(void) {
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        /* Let the ImGui menu see every event first; if it captured the event
         * (typing in a field, rebinding, clicking a menu) the game ignores it. */
        int consumed = menu_overlay_process_event(&ev);
        switch (ev.type) {
        case SDL_QUIT:
            return false;
        case SDL_KEYDOWN:
            if (!consumed) {
                /* Esc quits only when the menu isn't using it (rebind-cancel). */
                if (ev.key.keysym.sym == SDLK_ESCAPE) return false;
                /* Save-state hotkeys (mirror File -> Save / Load). */
                if (ev.key.keysym.sym == SDLK_F5) snesrecomp_save_state("smk_state.sav");
                if (ev.key.keysym.sym == SDLK_F8) snesrecomp_load_state("smk_state.sav");
                if (ev.key.keysym.sym == SDLK_F12 && !ev.key.repeat)
                    s_screenshot_requested = true;
            }
            break;
        case SDL_MOUSEMOTION:
            if (!consumed)
                recomp_input_accumulate_mouse(ev.motion.xrel, ev.motion.yrel);
            break;
        default:
            break;
        }
    }
    if (menu_overlay_quit_requested()) return false;
    return true;
}

/* Wait until the next frame is due. Deadlines are counted from each other, so
 * a late frame or an inexact sleep is made up instead of adding up. */
/* The V-Sync menu item, applied to the renderer when it changes. Without
 * this the setting was only read at startup and never acted on. */
static void apply_vsync(void) {
    static int now = -1;
    int want = menu_overlay_get_vsync() ? 1 : 0;
    if (!s_renderer || want == now) return;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    if (SDL_RenderSetVSync(s_renderer, want) == 0) now = want;
#else
    now = want;      /* set when the renderer was made; cannot change here */
#endif
}

/* True when the display itself already paces the game: vsync is on and the
 * screen refreshes at the rate the game runs at. Sleeping on top of that
 * would make every frame wait twice -- first for the refresh, then for our
 * own deadline -- and that lands a frame late now and then, which is what a
 * judder looks like. With vsync off, or on a screen that refreshes at some
 * other rate, our own deadline is what keeps the game at its proper speed. */
static bool display_paces_us(void) {
    if (!menu_overlay_get_vsync() || !s_window) return false;
    SDL_DisplayMode mode;
    int idx = SDL_GetWindowDisplayIndex(s_window);
    if (idx < 0 || SDL_GetCurrentDisplayMode(idx, &mode) != 0 || mode.refresh_rate <= 0)
        return false;
    double diff = (double)mode.refresh_rate - s_frame_rate;
    return diff < 1.5 && diff > -1.5;
}

void platform_frame_sync(void) {
    if (s_headless) return;   /* run as fast as the host allows */
    apply_vsync();
    double freq = (double)SDL_GetPerformanceFrequency();
    double frame = freq / s_frame_rate;
    double now = (double)SDL_GetPerformanceCounter();
    s_next_frame += frame;
    if (now - s_next_frame > 4 * frame) s_next_frame = now; /* stalled */
    if (display_paces_us()) { s_next_frame = now; return; }
    double remaining_ms = (s_next_frame - now) * 1000.0 / freq;
    if (remaining_ms >= 1.0) SDL_Delay((uint32_t)remaining_ms);
}

void platform_request_screenshot(void) {
    s_screenshot_requested = true;
}

/* A real SNES mouse needs the host pointer held in the window, and hidden:
 * the game draws its own. Only with a window, and never while a mouse script
 * is driving (a test run has no one at the mouse). */
void platform_set_mouse_relative(bool on) {
    static bool now = false;
    if (!s_window || on == now) return;
    if (SDL_SetRelativeMouseMode(on ? SDL_TRUE : SDL_FALSE) == 0) now = on;
}

/* Put the host pointer on a SNES pixel: the inverse of the mapping below.
 * Used when the game moves its own cursor, so the two stay together instead
 * of the steering dragging the game's cursor back. */
void platform_warp_mouse_from_snes(int x, int y) {
    if (!s_renderer || !s_window) return;
    int win_w = 0, win_h = 0, out_w = 0, out_h = 0;
    SDL_GetWindowSize(s_window, &win_w, &win_h);
    SDL_GetRendererOutputSize(s_renderer, &out_w, &out_h);
    if (win_w <= 0 || win_h <= 0 || out_w <= 0 || out_h <= 0) return;
    int menu_h = menu_overlay_get_menubar_height();
    int dst_h = out_h - menu_h;
    int rx, ry, rw, rh;
    snesrecomp_active_video_rect(&rx, &ry, &rw, &rh);
    int snes_w = rw / 2, snes_h = rh / 2;
    if (dst_h <= 0 || snes_w <= 0 || snes_h <= 0) return;
    /* The centre of the pixel, so the round trip through the mapping holds. */
    int mx = (2 * x + 1) * out_w / (2 * snes_w);
    int my = menu_h + (2 * y + 1) * dst_h / (2 * snes_h);
    SDL_WarpMouseInWindow(s_window, mx * win_w / out_w, my * win_h / out_h);
}

bool platform_mouse_to_snes(int *x, int *y) {
    /* A scripted mouse IS the pointer; the real cursor is irrelevant here (and
     * would make headless runs depend on where the user happened to leave it). */
    if (recomp_input_mouse_script_active()) return recomp_input_mouse_script_pointer(x, y);
    if (!s_renderer || !s_window) return false;

    int mx, my;
    SDL_GetMouseState(&mx, &my);

    /* SDL_GetMouseState is in window coordinates; the destination rect below is
     * in renderer output coordinates. They differ on HiDPI displays. */
    int win_w = 0, win_h = 0, out_w = 0, out_h = 0;
    SDL_GetWindowSize(s_window, &win_w, &win_h);
    SDL_GetRendererOutputSize(s_renderer, &out_w, &out_h);
    if (win_w <= 0 || win_h <= 0 || out_w <= 0 || out_h <= 0) return false;
    mx = mx * out_w / win_w;
    my = my * out_h / win_h;

    /* Same destination rect present_frame draws the game into. */
    int menu_h = menu_overlay_get_menubar_height();
    int dst_h = out_h - menu_h;
    if (dst_h <= 0) return false;
    if (mx < 0 || mx >= out_w || my < menu_h || my >= out_h) return false;

    /* The source rect is the active picture at 2x (512x448 for 224 NTSC lines),
     * so halving gives SNES pixels. */
    int rx, ry, rw, rh;
    snesrecomp_active_video_rect(&rx, &ry, &rw, &rh);
    int snes_w = rw / 2, snes_h = rh / 2;
    if (snes_w <= 0 || snes_h <= 0) return false;

    int sx = mx * snes_w / out_w;
    int sy = (my - menu_h) * snes_h / dst_h;
    if (sx < 0) sx = 0; else if (sx >= snes_w) sx = snes_w - 1;
    if (sy < 0) sy = 0; else if (sy >= snes_h) sy = snes_h - 1;

    *x = sx;
    *y = sy;
    return true;
}

void platform_shutdown(void) {
    if (s_record_pipe) {
#ifdef _WIN32
        _pclose(s_record_pipe);
#else
        pclose(s_record_pipe);
#endif
        s_record_pipe = NULL;
    }
    menu_overlay_shutdown();

    if (s_toast_tex) SDL_DestroyTexture(s_toast_tex);
    s_toast_tex = NULL;

#ifdef SNESRECOMP_HAS_TTF
    if (s_font) TTF_CloseFont(s_font);
    s_font = NULL;
    TTF_Quit();
#endif

    if (s_audio_dev > 0) {
        SDL_CloseAudioDevice(s_audio_dev);
        s_audio_dev = 0;
    }
    if (s_texture)  SDL_DestroyTexture(s_texture);
    if (s_renderer) SDL_DestroyRenderer(s_renderer);
    if (s_window)   SDL_DestroyWindow(s_window);
    SDL_Quit();
    s_texture  = NULL;
    s_renderer = NULL;
    s_window   = NULL;
}
