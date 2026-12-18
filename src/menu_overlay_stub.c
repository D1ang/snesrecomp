/*
 * menu_overlay_stub.c -- no menu bar, used when SNESRECOMP_MENU is OFF.
 *
 * There is no overlay and nothing is drawn over the picture, but the
 * settings are still honoured: the same smk_config.ini the overlay writes
 * is read once at startup. Someone who turns the bar off keeps the window
 * scale, the frame rate and the rest they had, and can still change them by
 * editing that file. Without this the build silently fell back to other
 * defaults -- 50 Hz, a smoothing filter, and the timed engine.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "snesrecomp/menu_overlay.h"
#include "snesrecomp/input.h"

#define SMK_CONFIG_PATH "smk_config.ini"

static struct {
    int scale, vsync, filter, scanlines, show_fps, rate60, engine_native;
    int volume, snes_mouse, mute;
} s_cfg = { 3, 1, 1, 0, 0, 1, 1, 100, 0, 0 };

static void config_read_once(void) {
    static int done;
    if (done) return;
    done = 1;
    FILE *f = fopen(SMK_CONFIG_PATH, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        *eq = 0;
        int v = atoi(eq + 1);
        struct { const char *name; int *at; } keys[] = {
            {"scale", &s_cfg.scale}, {"vsync", &s_cfg.vsync}, {"filter", &s_cfg.filter},
            {"scanlines", &s_cfg.scanlines}, {"show_fps", &s_cfg.show_fps},
            {"rate60", &s_cfg.rate60}, {"engine_native", &s_cfg.engine_native},
            {"volume", &s_cfg.volume}, {"snes_mouse", &s_cfg.snes_mouse},
            {"mute", &s_cfg.mute},
        };
        for (unsigned i = 0; i < sizeof keys / sizeof *keys; i++)
            if (!strcmp(line, keys[i].name)) *keys[i].at = v;
    }
    fclose(f);
}

void  menu_overlay_init(struct SDL_Window *w, struct SDL_Renderer *r) { (void)w; (void)r; }
void  menu_overlay_shutdown(void) {}
void  menu_overlay_set_host(const struct MenuHost *h) { (void)h; }
int   menu_overlay_process_event(const void *e) { (void)e; return 0; }
void  menu_overlay_render(struct SDL_Renderer *r) { (void)r; }
int   menu_overlay_is_active(void) { return 0; }
int   menu_overlay_get_menubar_height(void) { return 0; }
void  menu_overlay_get_bar_color(int *r, int *g, int *b) { *r = 0; *g = 0; *b = 0; }
int   menu_overlay_quit_requested(void) { return 0; }
int   menu_overlay_take_reset(void) { return 0; }
int   menu_overlay_take_save_state(void) { return 0; }
int   menu_overlay_take_load_state(void) { return 0; }
int   menu_overlay_get_scale(void) { config_read_once(); return s_cfg.scale; }
int   menu_overlay_get_vsync(void) { config_read_once(); return s_cfg.vsync; }
int   menu_overlay_get_filter(void) { config_read_once(); return s_cfg.filter; }
int   menu_overlay_get_scanlines(void) { config_read_once(); return s_cfg.scanlines; }
int   menu_overlay_get_show_fps(void) { config_read_once(); return s_cfg.show_fps; }
int   menu_overlay_get_rate60(void) { config_read_once(); return s_cfg.rate60; }
int   menu_overlay_get_engine_native(void) { config_read_once(); return s_cfg.engine_native; }
float menu_overlay_get_volume(void) {
    config_read_once();
    return s_cfg.mute ? 0.0f : (float)s_cfg.volume / 100.0f;
}
int   menu_overlay_get_mouse_relative(void) { config_read_once(); return s_cfg.snes_mouse; }

/* Default keyboard bindings (P1 snes9x-style; P2 right-hand cluster). */
int menu_overlay_key_for_button(int player, int idx) {
    /* SDL scancodes — avoid including SDL here; values are stable ABI. */
    static const int p1[12] = { 29,27,229,40,82,81,80,79,4,22,20,26 };  /* B,Y,Sel,Start,U,D,L,R,A,X,L,R */
    static const int p2[12] = { 14,13,228,88,96,93,92,94,15,12,24,18 };
    if (idx < 0 || idx >= 12) return -1;
    if (player == 1) return p1[idx];
    if (player == 2) return p2[idx];
    return -1;
}
int menu_overlay_pad_button_for_button(int player, int idx) {
    /* SDL_GameControllerButton mapping: B=A,A=B,Y=X,X=Y,L=LB,R=RB,Sel=Back,
     * Start=Start,dpad U/D/L/R. */
    static const int pad[12] = { 0,2,4,6,11,12,13,14,1,3,9,10 };
    (void)player;
    if (idx < 0 || idx >= 12) return -1;
    return pad[idx];
}
