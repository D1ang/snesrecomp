/*
 * menu_overlay — Dear ImGui menu system for the SMK launcher.
 *
 * Persistent main menu bar (File / Graphics / Sound / Controller / Multiplayer /
 * Help) over the game, modelled on gb-recompiled's menu_gui. Supports keyboard
 * AND gamepad (Xbox-style SDL_GameController) bindings for BOTH players.
 *
 * The C++ implementation (menu_overlay.cpp) exposes this C API so the C SDL
 * platform + input layers can drive it. Disabled automatically in
 * headless/scripted runs (SMK_HEADLESS) so it never adds overhead or
 * intercepts input during automated flows.
 */
#ifndef SNESRECOMP_MENU_OVERLAY_H
#define SNESRECOMP_MENU_OVERLAY_H

#ifdef __cplusplus
extern "C" {
#endif

struct SDL_Window;
struct SDL_Renderer;

/* Lifecycle. init() is a no-op (stays disabled) when SMK_HEADLESS/SMK_SCRIPT is
 * set. All other calls are safe when disabled. */
void menu_overlay_init(struct SDL_Window *window, struct SDL_Renderer *renderer);
void menu_overlay_shutdown(void);

/* Feed an SDL_Event (void* to keep this header SDL-free).
 * Returns 1 if the menu captured the event (game should ignore it). */
int  menu_overlay_process_event(const void *sdl_event);

/* Build + render the menu for this frame (after the game frame is copied to the
 * renderer, before SDL_RenderPresent). */
void menu_overlay_render(struct SDL_Renderer *renderer);

/* 1 while the menu is capturing input — the game must ignore keyboard/pad. */
int  menu_overlay_is_active(void);

/* Height in pixels of the main menu bar (0 when the menu is disabled). The
 * platform renders the game below this so the menu never covers the HUD. */
int  menu_overlay_get_menubar_height(void);

/* Menu-bar background colour (0-255 RGB; 0,0,0 when disabled). The platform
 * clears the frame to this so any strip the bar doesn't paint matches the menu. */
void menu_overlay_get_bar_color(int *r, int *g, int *b);

/* Set by File -> Quit. */
int  menu_overlay_quit_requested(void);

/* One-shot emulator-control requests from the File menu (return 1 once and
 * clear). The host consumes these between frames:
 *   New        -> reset/restart the emulator
 *   Save State -> snesrecomp_save_state()
 *   Load State -> snesrecomp_load_state()
 */
int  menu_overlay_take_reset(void);
int  menu_overlay_take_save_state(void);
int  menu_overlay_take_load_state(void);

/* ---- Settings accessors (polled by the platform each frame) ---- */
int   menu_overlay_get_scale(void);
int   menu_overlay_get_vsync(void);
int   menu_overlay_get_filter(void);      /* 0=nearest, 1=linear */
int   menu_overlay_get_scanlines(void);
int   menu_overlay_get_show_fps(void);
int   menu_overlay_get_rate60(void);   /* -1 = the cartridge's own rate */
int   menu_overlay_get_engine_native(void);  /* 1 = translated C only */
float menu_overlay_get_volume(void);
/* Controller > "SNES mouse (speed setting works)": the host pointer is held in
 * the window and the game's own speed setting drives the cursor. Off: the
 * cursor simply follows the host pointer. */
int   menu_overlay_get_mouse_relative(void);      /* 0.0..1.0 (already 0 when muted) */

/* ---- Per-player input bindings (player = 1 or 2) ---- */
/* Keyboard SDL_Scancode bound to a SNES button (SNES_BTN_IDX_*), or -1. */
int menu_overlay_key_for_button(int player, int snes_btn_idx);
/* Gamepad SDL_GameControllerButton bound to a SNES button, or -1. */
int menu_overlay_pad_button_for_button(int player, int snes_btn_idx);

/* What the program using this overlay is, so the menu bar shows what
 * applies to it. snesrecomp serves more than one recompilation: without
 * this every game got the kart's menus, including a Multiplayer entry and
 * a link to the kart's repository. The defaults keep that behaviour, so a
 * host that says nothing sees no change. */
typedef struct MenuHost {
    const char *repo_url;    /* Help -> Source repository */
    int players;             /* 1 hides the P2 half of the controller box */
    int multiplayer;         /* 0 hides the Multiplayer menu */
    int emulated_cpu;        /* 0 hides the Engine menu: there is no choice */
} MenuHost;

void menu_overlay_set_host(const MenuHost *host);

#ifdef __cplusplus
}
#endif

#endif /* SNESRECOMP_MENU_OVERLAY_H */
