#include "desktop.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "assets_gen.h"

#ifndef FW_VERSION
#define FW_VERSION "0.0.0"
#endif

/* Apps by the names that the Flipper's loader knows, with a label that fits a
 * dock tile. */
static const struct {
    const char* app;
    const char* label;
    const gfx_icon_t* icon;
} apps[] = {
    {"Sub-GHz", "Sub-GHz", &icon_subghz},
    {"NFC", "NFC", &icon_nfc},
    {"125 kHz RFID", "RFID", &icon_rfid},
    {"Infrared", "Infrared", &icon_ir},
    {"iButton", "iButton", &icon_ibutton},
    {"Bad KB", "Bad KB", &icon_badusb},
    {"GPIO", "GPIO", &icon_expansion},
    {"U2F", "U2F", &icon_u2f},
    {"Flipware", "Flipware", &icon_settings},
};
#define APP_COUNT (int)(sizeof(apps) / sizeof(apps[0]))

const char* desktop_app(int index) {
    return index >= 0 && index < APP_COUNT ? apps[index].app : NULL;
}

/* ---- colours ---- */

static uint32_t luminance(uint32_t c) {
    return ((c >> 16 & 255) * 54 + (c >> 8 & 255) * 183 + (c & 255) * 19) >> 8;
}

static uint32_t dimmed(uint32_t c, uint32_t of256) {
    return ((c >> 16 & 255) * of256 >> 8) << 16 | ((c >> 8 & 255) * of256 >> 8) << 8 |
           ((c & 255) * of256 >> 8);
}

void desktop_set_colours(uint32_t bg, uint32_t fg) {
    static const uint32_t colours[DT_C_COUNT] = {
        [DT_C_BG] = 0x121418,
        [DT_C_BG_DOT] = 0x24282f,
        [DT_C_PANEL] = 0x1d2025,
        [DT_C_PANEL_ALT] = 0x2a2e35,
        [DT_C_BORDER] = 0x40464f,
        [DT_C_SHADOW] = 0x07080a,
        [DT_C_TEXT] = 0xe8e8e8,
        [DT_C_TEXT_DIM] = 0x8d939d,
        [DT_C_OK] = 0x45d483,
        [DT_C_WARN] = 0xff5151,
    };
    for(int i = 0; i < DT_C_COUNT; i++)
        if(colours[i]) gfx_set_palette((uint8_t)i, colours[i]);

    /* The accent has to stand out from the dark panels. */
    uint32_t accent = luminance(bg) >= luminance(fg) ? bg : fg;
    if(luminance(accent) < 40) accent = DT_ORANGE;
    gfx_set_palette(DT_C_ACCENT, accent);
    gfx_set_palette(DT_C_ACCENT_DIM, dimmed(accent, 122));
    gfx_set_palette(DT_C_ON_ACCENT, luminance(accent) > 90 ? 0x000000 : 0xffffff);
    gfx_set_palette(DT_C_LCD_OFF, dimmed(accent, 43));
    gfx_set_palette(DT_C_LCD_BG, bg);
    gfx_set_palette(DT_C_LCD_FG, fg);
}

void desktop_state_init(desktop_state_t* s) {
    memset(s, 0, sizeof(*s));
    s->battery_pct = -1;
    s->battery_health_pct = -1;
    s->battery_cycles = -1;
    strcpy(s->cwd, "/ext");
    dt_config_default(&s->config);
}

bool desktop_is_mirror(const desktop_state_t* s) {
    return s->locked || s->focus == DT_FOCUS_MIRROR;
}

/* ---- file list ---- */

bool desktop_is_root(const char* path) {
    return strcmp(path, "/ext") == 0;
}

static int parent_row(const desktop_state_t* s) {
    return desktop_is_root(s->cwd) ? 0 : 1;
}

static bool files_fill_page(const desktop_state_t* s) {
    return s->files_large && s->focus == DT_FOCUS_FILES;
}

int desktop_files_y(const desktop_state_t* s) {
    return files_fill_page(s) ? PAGE_Y : FLIP_Y + FLIP_H + 4;
}

int desktop_files_visible(const desktop_state_t* s) {
    return files_fill_page(s) ? PAGE_ROWS : 4;
}

int desktop_files_rows(const desktop_state_t* s) {
    return parent_row(s) + s->files.total;
}

const dt_file_t* desktop_files_at(const desktop_state_t* s, int row) {
    static const dt_file_t up = {.name = "..", .is_dir = true};
    row -= parent_row(s);
    if(row == -1) return &up;
    row -= s->files.before;
    return row >= 0 && row < s->files.count ? &s->files.item[row] : NULL;
}

void desktop_files_clamp(desktop_state_t* s) {
    const int rows = desktop_files_rows(s), visible = desktop_files_visible(s);
    if(s->file_sel >= rows) s->file_sel = rows - 1;
    if(s->file_sel < 0) s->file_sel = 0;
    if(s->file_scroll > rows - visible) s->file_scroll = rows - visible;
    if(s->file_sel >= s->file_scroll + visible) s->file_scroll = s->file_sel - visible + 1;
    if(s->file_sel < s->file_scroll) s->file_scroll = s->file_sel;
    if(s->file_scroll < 0) s->file_scroll = 0;
}

/* ---- widgets ---- */

static void window(int x, int y, int w, int h, const char* title, bool focused) {
    uint8_t edge = focused ? DT_C_ACCENT : DT_C_BORDER;
    gfx_fill_rect(x + 2, y + 2, w, h, DT_C_SHADOW);
    gfx_fill_rect(x, y, w, h, DT_C_PANEL);
    gfx_fill_rect(x, y, w, TITLE_H, edge);
    gfx_rect(x, y, w, h, edge);
    gfx_text_fit(
        x + 4, y + 9, font_primary, title, w - 8, focused ? DT_C_ON_ACCENT : DT_C_TEXT);
}

static void background(void) {
    gfx_clear(DT_C_BG);
    for(int y = TOPBAR_H + 3; y < HINT_Y; y += 8)
        for(int x = 3; x < GFX_W; x += 8) gfx_pixel(x, y, DT_C_BG_DOT);
}

static void topbar(const desktop_state_t* s) {
    gfx_fill_rect(0, 0, GFX_W, TOPBAR_H, DT_C_PANEL);
    gfx_hline(0, TOPBAR_H - 1, GFX_W, DT_C_BORDER);

    int x = 6;
    x += gfx_text(x, 11, font_title, "Flipper", DT_C_ACCENT);
    const int left = x + 4;

    /* Right side, laid out right to left. */
    x = GFX_W - 6;
    char clock[16] = "--:--";
    if(s->have_clock && s->config.clock_12h)
        snprintf(clock, sizeof(clock), "%u:%02u %s", s->hour % 12 ? s->hour % 12 : 12, s->minute,
                 s->hour < 12 ? "AM" : "PM");
    else if(s->have_clock)
        snprintf(clock, sizeof(clock), "%02u:%02u", s->hour, s->minute);
    x -= gfx_text_width(font_primary, clock);
    gfx_text(x, 10, font_primary, clock, s->have_clock ? DT_C_TEXT : DT_C_TEXT_DIM);

    x -= 8 + icon_battery.w;
    gfx_icon(x, 3, &icon_battery, s->battery_pct >= 0 ? DT_C_TEXT : DT_C_TEXT_DIM);
    if(s->battery_pct >= 0) {
        int fill = (s->battery_pct * 20 + 50) / 100;
        uint8_t c = s->battery_pct <= 15 ? DT_C_WARN : DT_C_OK;
        gfx_fill_rect(x + 2, 5, fill, 4, c);
        char pct[6];
        snprintf(pct, sizeof(pct), "%d%%", s->battery_pct);
        int pw = gfx_text_width(font_secondary, pct);
        gfx_text(x - pw - 3, 10, font_secondary, pct, DT_C_TEXT);
        x -= pw + 3;
        if(s->charging) {
            x -= icon_charging.w + 2;
            gfx_icon(x, 2, &icon_charging, DT_C_ACCENT);
        }
        /* Battery wear, dim: "98% hp 312 cyc". Health under 80% is worn. */
        char wear[24] = "";
        int n = 0;
        if(s->battery_health_pct >= 0)
            n += snprintf(wear + n, sizeof(wear) - n, "%d%% hp", s->battery_health_pct);
        if(s->battery_cycles >= 0)
            snprintf(wear + n, sizeof(wear) - n, "%s%d cyc", n ? " " : "", s->battery_cycles);
        if(wear[0]) {
            int ww = gfx_text_width(font_secondary, wear);
            x -= ww + 6;
            uint8_t wc = (s->battery_health_pct >= 0 && s->battery_health_pct < 80) ?
                             DT_C_WARN :
                             DT_C_TEXT_DIM;
            gfx_text(x, 10, font_secondary, wear, wc);
        }
    }

    x -= 8 + icon_sd.w;
    gfx_icon(x, 3, &icon_sd, s->sd_present ? DT_C_TEXT : DT_C_BORDER);

    const char* link = s->link_up ? "Linked" : "No link";
    x -= 8 + gfx_text_width(font_secondary, link);
    gfx_text(x, 10, font_secondary, link, s->link_up ? DT_C_OK : DT_C_WARN);
    x -= 4 + icon_expansion.w;
    gfx_icon(x, 3, &icon_expansion, s->link_up ? DT_C_OK : DT_C_WARN);

    if(left + gfx_text_width(font_secondary, "Desktop") + 4 <= x)
        gfx_text(left, 10, font_secondary, "Desktop", DT_C_TEXT_DIM);
}

static void lcd(const desktop_state_t* s) {
    const int lcd_w = 128 * FLIP_SCALE, lcd_h = 64 * FLIP_SCALE;
    if(s->have_frame) {
        /* Portrait (64x128) only fits the 256x128 LCD at 1x; centre it. */
        const bool portrait = s->frame_orientation >= 2;
        const int w = portrait ? 64 : lcd_w;
        const int x = LCD_X + (lcd_w - w) / 2;
        gfx_fill_rect(LCD_X, LCD_Y, x - LCD_X, lcd_h, DT_C_LCD_OFF);
        gfx_fill_rect(x + w, LCD_Y, LCD_X + lcd_w - (x + w), lcd_h, DT_C_LCD_OFF);
        gfx_flipper_frame(
            x, LCD_Y, w, lcd_h, s->frame, s->frame_orientation, DT_C_LCD_FG, DT_C_LCD_BG);
        return;
    }
    gfx_fill_rect(LCD_X, LCD_Y, lcd_w, lcd_h, DT_C_LCD_OFF);
    const char* msg = s->link_up ? "Waiting for screen..." : "Waiting for Flipper...";
    int w = gfx_text_width(font_primary, msg);
    gfx_text(LCD_X + (lcd_w - w) / 2, LCD_Y + lcd_h / 2 + 3, font_primary, msg, DT_C_ACCENT);
}

/* As the module's stock firmware shows it: twice as wide, three times as tall. */
static void mirror_lcd(const desktop_state_t* s) {
    if(s->frame_orientation >= 2) {
        gfx_fill_rect(32, 0, 256, 228, DT_C_LCD_BG);
        gfx_flipper_frame(
            104, 4, 112, 224, s->frame, s->frame_orientation, DT_C_LCD_FG, DT_C_LCD_BG);
    } else {
        gfx_fill_rect(32, 0, 256, 24, DT_C_LCD_BG);
        gfx_fill_rect(32, 216, 256, 12, DT_C_LCD_BG);
        gfx_flipper_frame(
            32, 24, 256, 192, s->frame, s->frame_orientation, DT_C_LCD_FG, DT_C_LCD_BG);
    }
}

static void mirror(const desktop_state_t* s) {
    gfx_clear(DT_C_LCD_BG);
    mirror_lcd(s);
    const char* note = NULL;
    if(s->locked)
        note = "Locked: enter the PIN on the Flipper";
    else if(s->input_ready)
        note = "Tab = desktop";
    if(note) {
        const int w = gfx_text_width(font_secondary, note);
        gfx_text((GFX_W - w) / 2, HINT_Y + 9, font_secondary, note, DT_C_LCD_FG);
    }
}

void desktop_render_flipper(const desktop_state_t* s) {
    if(desktop_is_mirror(s))
        mirror_lcd(s);
    else if(s->dialog.kind != DT_DIALOG_NONE)
        desktop_render(s); /* the dialog is on top of it */
    else if(!s->settings_open && !files_fill_page(s))
        lcd(s);
}

static void flipper_window(const desktop_state_t* s) {
    window(FLIP_X, FLIP_Y, FLIP_W, FLIP_H, "Flipper", s->focus == DT_FOCUS_FLIPPER);
    lcd(s);
}

static const gfx_icon_t* icon_for(const char* name, bool is_dir) {
    if(strcmp(name, "..") == 0) return &icon_back;
    if(is_dir) return &icon_dir;
    const char* dot = strrchr(name, '.');
    if(!dot) return &icon_file;
    static const struct {
        const char* ext;
        const gfx_icon_t* icon;
    } map[] = {
        {".sub", &icon_subghz},
        {".nfc", &icon_nfc},
        {".rfid", &icon_rfid},
        {".ir", &icon_ir},
        {".ibtn", &icon_ibutton},
        {".u2f", &icon_u2f},
        {".fap", &icon_apps},
        {".js", &icon_js},
        {".fmf", &icon_music},
        {".txt", &icon_file},
    };
    for(size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if(strcasecmp(dot, map[i].ext) == 0) return map[i].icon;
    return &icon_unknown;
}

static const gfx_icon_t* icon_for_entry(const char* entry) {
    if(entry[0] == '/') return icon_for(entry, false);
    for(int i = 0; i < APP_COUNT; i++)
        if(strcmp(apps[i].app, entry) == 0) return apps[i].icon;
    return &icon_apps;
}

const char* desktop_app_label(const char* entry, char* buffer, size_t size) {
    if(!entry[0]) return "Empty";
    if(entry[0] != '/') {
        for(int i = 0; i < APP_COUNT; i++)
            if(strcmp(apps[i].app, entry) == 0) return apps[i].label;
        return entry;
    }
    const char* name = strrchr(entry, '/') + 1;
    snprintf(buffer, size, "%s", name);
    char* dot = strrchr(buffer, '.');
    if(dot && dot != buffer) *dot = 0;
    return buffer;
}

static void dock(const desktop_state_t* s) {
    bool focused = s->focus == DT_FOCUS_DOCK;
    window(DOCK_X, DOCK_Y, DOCK_W, DOCK_H, "Apps", focused);
    for(int i = 0; i < DOCK_TILES; i++) {
        const bool settings = i == DT_DOCK_SLOTS;
        const char* entry = settings ? "" : s->config.dock[i];
        const bool empty = !settings && !entry[0];
        int tx = DOCK_X + 2, ty = DOCK_Y + TITLE_H + 2 + i * DOCK_TILE_H;
        int tw = DOCK_W - 4, th = DOCK_TILE_H - 1;
        uint8_t fg = empty ? DT_C_BORDER : DT_C_TEXT;
        if(i == s->dock_sel && focused) {
            gfx_fill_round_rect(tx, ty, tw, th, DT_C_ACCENT);
            fg = DT_C_ON_ACCENT;
        } else if(i == s->dock_sel) {
            gfx_round_rect(tx, ty, tw, th, DT_C_BORDER);
        }
        const gfx_icon_t* icon = settings ? &icon_settings : icon_for_entry(entry);
        if(!empty) gfx_icon(tx + (tw - icon->w) / 2, ty + 1, icon, fg);
        char buffer[DT_DOCK_ENTRY_MAX];
        const char* label = settings ? "Settings" : desktop_app_label(entry, buffer, sizeof(buffer));
        int lw = gfx_text_width(font_tiny, label);
        if(lw > tw - 2) lw = tw - 2;
        gfx_text_fit(tx + (tw - lw) / 2, ty + th - 1, font_tiny, label, tw - 2, fg);
    }
}

static void format_size(uint32_t size, char* out, size_t n) {
    if(size < 1024)
        snprintf(out, n, "%luB", (unsigned long)size);
    else if(size < 1024 * 1024)
        snprintf(out, n, "%lu.%luK", (unsigned long)(size / 1024),
                 (unsigned long)(size % 1024 * 10 / 1024));
    else
        snprintf(out, n, "%lu.%luM", (unsigned long)(size >> 20),
                 (unsigned long)((size & 0xFFFFF) * 10 >> 20));
}

static void files_window(const desktop_state_t* s) {
    const bool focused = s->focus == DT_FOCUS_FILES;
    const int visible = desktop_files_visible(s), rows = desktop_files_rows(s);
    const int y0 = desktop_files_y(s);
    char title[DT_PATH_MAX + 8], right[40] = "";
    int room = FILES_W - 8;
    if(s->sd_present && s->sd_free_mb) {
        const unsigned long mb = s->sd_free_mb;
        if(mb < 1024)
            snprintf(right, sizeof(right), "%lu MB free", mb);
        else
            snprintf(right, sizeof(right), "%lu.%lu GB free", mb / 1024, mb % 1024 * 10 / 1024);
        room -= gfx_text_width(font_secondary, right) + 8;
    }
    /* The end of a long path says more than its start. */
    const char* path = s->cwd;
    while(gfx_text_width(font_primary, path) > room - 40 && strchr(path + 1, '/'))
        path = strchr(path + 1, '/');
    snprintf(title, sizeof(title), "Files  %s%s", path == s->cwd ? "" : "..", path);
    window(FILES_X, y0, FILES_W, TITLE_H + visible * FILES_ROW_H + 2, title, focused);
    if(right[0])
        gfx_text(FILES_X + FILES_W - 4 - gfx_text_width(font_secondary, right), y0 + 9,
                 font_secondary, right, focused ? DT_C_ON_ACCENT : DT_C_TEXT_DIM);

    int list_x = FILES_X + 2, list_y = y0 + TITLE_H + 1;
    int list_w = FILES_W - 4 - 6; /* leave room for the scrollbar */
    const char* empty = NULL;
    if(!s->link_up)
        empty = "Connect the Flipper to browse its SD card";
    else if(s->files_loading)
        empty = "Loading...";
    else if(!s->sd_present)
        empty = "No SD card";
    else if(rows == 0)
        empty = "Empty folder";
    if(empty) {
        gfx_text(list_x + 6, list_y + 2 * FILES_ROW_H, font_secondary, empty, DT_C_TEXT_DIM);
        return;
    }

    gfx_set_clip(list_x, list_y, list_w, visible * FILES_ROW_H);
    for(int i = 0; i < visible && s->file_scroll + i < rows; i++) {
        const int row = s->file_scroll + i;
        const dt_file_t* f = desktop_files_at(s, row);
        int y = list_y + i * FILES_ROW_H;
        uint8_t fg = DT_C_TEXT, dim = DT_C_TEXT_DIM;
        if(row == s->file_sel) {
            gfx_fill_round_rect(
                list_x, y, list_w, FILES_ROW_H, focused ? DT_C_ACCENT : DT_C_PANEL_ALT);
            if(focused) fg = dim = DT_C_ON_ACCENT;
        }
        if(!f) { /* on its way */
            gfx_text(list_x + 17, y + 9, font_secondary, "...", dim);
            continue;
        }
        gfx_icon(list_x + 3, y + 1, icon_for(f->name, f->is_dir), fg);
        int name_max = list_w - 18 - 40;
        gfx_text_fit(list_x + 17, y + 9, font_secondary, f->name, name_max, fg);
        if(!f->is_dir) {
            char sz[24];
            format_size(f->size, sz, sizeof(sz));
            int w = gfx_text_width(font_secondary, sz);
            gfx_text(list_x + list_w - 4 - w, y + 9, font_secondary, sz, dim);
        }
    }
    gfx_reset_clip();

    /* Flipper-style scrollbar: dotted track, solid thumb. */
    int sb_x = FILES_X + FILES_W - 5, sb_y = list_y + 1, sb_h = visible * FILES_ROW_H - 2;
    if(rows > visible) {
        for(int y = sb_y; y < sb_y + sb_h; y += 2) gfx_pixel(sb_x + 1, y, DT_C_BORDER);
        int thumb_h = sb_h * visible / rows;
        if(thumb_h < 4) thumb_h = 4;
        int thumb_y = sb_y + (sb_h - thumb_h) * s->file_scroll / (rows - visible);
        gfx_fill_rect(sb_x, thumb_y, 3, thumb_h, focused ? DT_C_ACCENT : DT_C_TEXT_DIM);
    }
}

/* ---- settings ---- */

static const char* setting_value(const desktop_state_t* s, int row, char* buffer, size_t size) {
    const dt_config_t* c = &s->config;
    switch(row) {
    case DT_SET_COLOURS: return dt_colours_names[c->colours];
    case DT_SET_CLOCK: return c->clock_12h ? "12 h" : "24 h";
    case DT_SET_START: return dt_start_names[c->start];
    case DT_SET_HIDDEN: return c->show_hidden ? "Shown" : "Hidden";
    case DT_SET_MOUSE: return c->mouse ? "On" : "Off";
    case DT_SET_RESET: return "";
    default: return desktop_app_label(c->dock[row - DT_SET_DOCK], buffer, size);
    }
}

static void settings_window(const desktop_state_t* s) {
    static const char* const names[] = {
        [DT_SET_COLOURS] = "Colours",
        [DT_SET_CLOCK] = "Clock",
        [DT_SET_START] = "Start with",
        [DT_SET_HIDDEN] = "Files that start with a dot",
        [DT_SET_MOUSE] = "Mouse on the Flipper's screen",
        [DT_SET_RESET] = "Reset these settings",
    };
    window(FILES_X, PAGE_Y, FILES_W, PAGE_H, "Settings", true);
    for(int i = 0; i < DT_SET_COUNT; i++) {
        const int y = PAGE_Y + TITLE_H + 1 + i * FILES_ROW_H;
        const bool selected = i == s->setting_sel;
        uint8_t fg = DT_C_TEXT;
        if(selected) {
            gfx_fill_round_rect(FILES_X + 2, y, FILES_W - 4, FILES_ROW_H, DT_C_ACCENT);
            fg = DT_C_ON_ACCENT;
        }
        char name[24], value[DT_DOCK_ENTRY_MAX];
        const bool is_dock = i >= DT_SET_DOCK && i < DT_SET_DOCK + DT_DOCK_SLOTS;
        if(is_dock) snprintf(name, sizeof(name), "Apps, place %d", i - DT_SET_DOCK + 1);
        gfx_text(FILES_X + 8, y + 9, font_secondary, is_dock ? name : names[i], fg);
        const char* text = setting_value(s, i, value, sizeof(value));
        if(!text[0]) continue;
        int w = gfx_text_width(font_secondary, text);
        if(w > 120) w = 120;
        int x = FILES_X + FILES_W - 20 - w;
        gfx_text_fit(x, y + 9, font_secondary, text, 120, fg);
        if(selected) {
            gfx_text(x - 9, y + 9, font_secondary, "<", fg);
            gfx_text(FILES_X + FILES_W - 15, y + 9, font_secondary, ">", fg);
        }
    }
    gfx_text(FILES_X + 8, PAGE_Y + PAGE_H - 6, font_secondary,
             "Flipware VGM firmware " FW_VERSION "    Saved on the Flipper's SD card",
             DT_C_TEXT_DIM);
}

/* ---- dialogs ---- */

#define DIALOG_ITEM_H 13
#define DIALOG_TEXT_CHARS 44

static void dialog_box(const dt_dialog_t* d, int* x, int* y, int* w, int* h) {
    if(d->kind == DT_DIALOG_TEXT) {
        *w = 280;
        *h = TITLE_H + 22;
    } else {
        *w = d->message[0] ? 220 : 130;
        *h = TITLE_H + 3 + (d->message[0] ? 14 : 0) + d->count * DIALOG_ITEM_H + 1;
    }
    *x = (GFX_W - *w) / 2;
    *y = (GFX_H - *h) / 2;
}

static void dialog(const dt_dialog_t* d) {
    int x, y, w, h;
    dialog_box(d, &x, &y, &w, &h);
    window(x, y, w, h, d->title, true);
    y += TITLE_H + 2;
    if(d->kind == DT_DIALOG_TEXT) {
        /* A fixed-width font, so that the cursor is easy to place. */
        const int cw = gfx_text_width(font_mono, "0");
        const int from = d->cursor > DIALOG_TEXT_CHARS ? d->cursor - DIALOG_TEXT_CHARS : 0;
        char shown[DIALOG_TEXT_CHARS + 1];
        snprintf(shown, sizeof(shown), "%s", d->text + from);
        gfx_fill_rect(x + 4, y + 2, w - 8, 15, DT_C_PANEL_ALT);
        gfx_text(x + 7, y + 13, font_mono, shown, DT_C_TEXT);
        gfx_vline(x + 6 + (d->cursor - from) * cw, y + 4, 11, DT_C_ACCENT);
        return;
    }
    if(d->message[0]) {
        gfx_text_fit(x + 8, y + 10, font_secondary, d->message, w - 16, DT_C_TEXT);
        y += 14;
    }
    for(int i = 0; i < d->count; i++) {
        uint8_t fg = DT_C_TEXT;
        if(i == d->sel) {
            gfx_fill_round_rect(
                x + 3, y + i * DIALOG_ITEM_H, w - 6, DIALOG_ITEM_H - 1, DT_C_ACCENT);
            fg = DT_C_ON_ACCENT;
        }
        gfx_text_fit(
            x + 8, y + i * DIALOG_ITEM_H + 10, font_secondary, d->item[i].label, w - 16, fg);
    }
}

/* ---- hit tests ---- */

static bool inside(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && y >= ry && x < rx + rw && y < ry + rh;
}

int desktop_hit_file(const desktop_state_t* s, int x, int y) {
    const int top = desktop_files_y(s) + TITLE_H + 1;
    if(!inside(x, y, FILES_X, top, FILES_W, desktop_files_visible(s) * FILES_ROW_H)) return -1;
    const int row = s->file_scroll + (y - top) / FILES_ROW_H;
    return row < desktop_files_rows(s) ? row : -1;
}

int desktop_hit_dock(int x, int y) {
    const int top = DOCK_Y + TITLE_H + 2;
    if(!inside(x, y, DOCK_X, top, DOCK_W, DOCK_TILES * DOCK_TILE_H)) return -1;
    return (y - top) / DOCK_TILE_H;
}

int desktop_hit_setting(int x, int y) {
    const int top = PAGE_Y + TITLE_H + 1;
    if(!inside(x, y, FILES_X, top, FILES_W, DT_SET_COUNT * FILES_ROW_H)) return -1;
    return (y - top) / FILES_ROW_H;
}

int desktop_hit_dialog(const dt_dialog_t* d, int x, int y) {
    int bx, by, bw, bh;
    dialog_box(d, &bx, &by, &bw, &bh);
    if(!inside(x, y, bx, by, bw, bh)) return -2;
    if(d->kind != DT_DIALOG_MENU) return -1;
    by += TITLE_H + 2 + (d->message[0] ? 14 : 0);
    if(!inside(x, y, bx, by, bw, d->count * DIALOG_ITEM_H)) return -1;
    return (y - by) / DIALOG_ITEM_H;
}

static void hint_bar(const desktop_state_t* s) {
    gfx_fill_rect(0, HINT_Y, GFX_W, GFX_H - HINT_Y, DT_C_PANEL);
    gfx_hline(0, HINT_Y, GFX_W, DT_C_BORDER);
    const char* hint;
    if(!s->input_ready)
        hint = "For keyboard and mouse, connect the module's USB-C to a computer";
    else if(s->dialog.kind == DT_DIALOG_TEXT)
        hint = "Type a name   Enter = done   Esc = cancel";
    else if(s->dialog.kind == DT_DIALOG_MENU)
        hint = "Up/Down choose   Enter = do it   Esc = cancel";
    else if(s->settings_open)
        hint = "Up/Down choose   Left/Right change   Esc = done";
    else if(s->focus == DT_FOCUS_FLIPPER)
        hint = "Arrows Enter Esc and typing go to the Flipper   Tab = next";
    else if(s->focus == DT_FOCUS_FILES)
        hint = "Enter open   Shift+Enter menu   Bksp up   Space large";
    else
        hint = "Up/Down choose   Enter open   Tab = next";
    int right = GFX_W - 6;
    if(s->status[0]) {
        int w = gfx_text_width(font_secondary, s->status);
        gfx_text(right - w, HINT_Y + 9, font_secondary, s->status, DT_C_ACCENT);
        right -= w + 8;
    }
    gfx_text_fit(6, HINT_Y + 9, font_secondary, hint, right - 6, DT_C_TEXT_DIM);
}

void desktop_render(const desktop_state_t* s) {
    gfx_reset_clip();
    if(desktop_is_mirror(s)) {
        mirror(s);
        return;
    }
    background();
    topbar(s);
    if(s->settings_open) {
        settings_window(s);
    } else if(files_fill_page(s)) {
        files_window(s);
    } else {
        flipper_window(s);
        dock(s);
        files_window(s);
    }
    if(s->dialog.kind != DT_DIALOG_NONE) dialog(&s->dialog);
    hint_bar(s);
}
