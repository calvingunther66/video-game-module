#pragma once
/*
 * Flipper Desktop: what the VGM draws on HDMI and streams to a computer. Pure
 * rendering from a state struct, and the geometry that mouse clicks need; the
 * firmware glue (desktop_task.c) owns the state and decides when to redraw.
 */
#include "desktop_config.h"
#include "desktop_files.h"
#include "gfx.h"

/* Palette indices; desktop_set_colours() loads the colours. */
enum {
    DT_C_BG = 0,
    DT_C_BG_DOT,
    DT_C_PANEL,
    DT_C_PANEL_ALT,
    DT_C_BORDER,
    DT_C_SHADOW,
    DT_C_TEXT,
    DT_C_TEXT_DIM,
    DT_C_ACCENT,
    DT_C_ACCENT_DIM,
    DT_C_ON_ACCENT,
    DT_C_LCD_BG,
    DT_C_LCD_FG,
    DT_C_OK,
    DT_C_WARN,
    DT_C_LCD_OFF,
    DT_C_COUNT,
};

#define DT_ORANGE 0xff8200u

typedef enum {
    DT_FOCUS_FLIPPER = 0,
    DT_FOCUS_FILES,
    DT_FOCUS_DOCK,
    DT_FOCUS_MIRROR, /* the Flipper's screen alone, filling the picture */
    DT_FOCUS_COUNT,
} dt_focus_t;

/* The Flipper's own limit for a path, with the terminating 0. */
#define DT_PATH_MAX 256
#define DT_STATUS_MAX 64

/* Layout (framebuffer pixels); also used to hit-test mouse clicks. */
#define TOPBAR_H 14
#define TITLE_H 12
#define HINT_Y (GFX_H - 12)
#define FLIP_SCALE 2
#define FLIP_X 6
#define FLIP_Y (TOPBAR_H + 4)
#define FLIP_W (128 * FLIP_SCALE + 6)
#define FLIP_H (TITLE_H + 64 * FLIP_SCALE + 5)
#define LCD_X (FLIP_X + 3)
#define LCD_Y (FLIP_Y + TITLE_H + 2)
#define DOCK_X (FLIP_X + FLIP_W + 6)
#define DOCK_Y FLIP_Y
#define DOCK_W (GFX_W - DOCK_X - 6)
#define DOCK_H FLIP_H
#define DOCK_TILE_H 18
#define DOCK_TILES (DT_DOCK_SLOTS + 1) /* the last one opens the settings */
#define FILES_X 6
#define FILES_W (GFX_W - 12)
#define FILES_ROW_H 11
#define PAGE_Y FLIP_Y /* the settings, and the file list when it is large */
#define PAGE_ROWS 17
#define PAGE_H (TITLE_H + PAGE_ROWS * FILES_ROW_H + 2)

/* A menu, with a message above it if it asks something; or a line of text. */
#define DT_DIALOG_ITEMS 8

typedef enum {
    DT_DIALOG_NONE,
    DT_DIALOG_MENU,
    DT_DIALOG_TEXT,
} dt_dialog_kind_t;

typedef struct {
    dt_dialog_kind_t kind;
    const char* title;
    char message[DT_PATH_MAX];
    struct {
        const char* label;
        uint8_t action; /* for the owner of the state */
    } item[DT_DIALOG_ITEMS];
    int count;
    int sel;
    uint8_t action; /* of a text dialog */
    char text[DT_PATH_MAX];
    int cursor;
} dt_dialog_t;

typedef enum {
    DT_SET_COLOURS,
    DT_SET_CLOCK,
    DT_SET_START,
    DT_SET_HIDDEN,
    DT_SET_MOUSE,
    DT_SET_DOCK, /* DT_DOCK_SLOTS rows */
    DT_SET_RESET = DT_SET_DOCK + DT_DOCK_SLOTS,
    DT_SET_COUNT,
} dt_setting_t;

typedef struct {
    /* Link and Flipper screen */
    bool link_up;
    bool locked; /* with a PIN: nothing but the Flipper's screen is shown */
    bool have_frame;
    uint8_t frame_orientation; /* PB_Gui_ScreenOrientation */
    uint8_t frame[1024];

    /* Top bar; battery_pct < 0 means unknown */
    int battery_pct;
    bool charging;
    /* Battery wear from the fuel gauge; < 0 means unknown */
    int battery_health_pct;
    int battery_cycles;
    bool sd_present;
    uint32_t sd_free_mb;
    bool have_clock;
    uint8_t hour, minute;

    dt_focus_t focus;
    bool input_ready; /* a computer shows this and sends its keys */

    /* File manager. Rows count the whole folder, with ".." as row 0. */
    char cwd[DT_PATH_MAX];
    dt_files_t files;
    int file_sel;
    int file_scroll;
    bool files_large;
    bool files_loading; /* and there is nothing to show meanwhile */

    int dock_sel;

    bool settings_open;
    int setting_sel;
    dt_config_t config;

    dt_dialog_t dialog;

    char status[DT_STATUS_MAX];
} desktop_state_t;

void desktop_state_init(desktop_state_t* s);

/* The Flipper's screen colours (RGB888); the desktop's accent goes with them. */
void desktop_set_colours(uint32_t bg, uint32_t fg);

/* Full redraw of the whole framebuffer. */
void desktop_render(const desktop_state_t* s);
/* After a new Flipper frame: redraws as little as possible. */
void desktop_render_flipper(const desktop_state_t* s);

/* Whether the Flipper's screen alone is shown. */
bool desktop_is_mirror(const desktop_state_t* s);

/* ---- file list ---- */

bool desktop_is_root(const char* path);
int desktop_files_y(const desktop_state_t* s);
int desktop_files_visible(const desktop_state_t* s); /* rows on the screen */
int desktop_files_rows(const desktop_state_t* s); /* rows in all */
/* NULL for a row that isn't loaded; "..": the row that leads out of here. */
const dt_file_t* desktop_files_at(const desktop_state_t* s, int row);
/* Keeps file_sel in the list and file_scroll around it. */
void desktop_files_clamp(desktop_state_t* s);

/* ---- hit tests: an index, or -1 ---- */

int desktop_hit_file(const desktop_state_t* s, int x, int y); /* a row */
int desktop_hit_dock(int x, int y);
int desktop_hit_setting(int x, int y);
int desktop_hit_dialog(const dt_dialog_t* d, int x, int y); /* an item; -2 outside the dialog */

/* What a dock entry or path is called and looks like. */
const char* desktop_app_label(const char* entry, char* buffer, size_t size);
/* The apps that the settings offer for the dock; NULL after the last. */
const char* desktop_app(int index);
