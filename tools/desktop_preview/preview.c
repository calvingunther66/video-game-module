/*
 * Renders scenes of the VGM desktop on a computer: app/desktop's drawing code
 * is portable. Each scene becomes a .raw file, the palette's 256 RGB565 values
 * and then the framebuffer; golden.py makes PNG files of them and compares
 * those with the ones in golden/.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "assets_gen.h"
#include "desktop.h"

static const char* out_dir;

static void save(const char* name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.raw", out_dir, name);
    FILE* f = fopen(path, "wb");
    if(!f || fwrite(gfx_palette, 1, sizeof(gfx_palette), f) != sizeof(gfx_palette) ||
       fwrite(gfx_fb, 1, sizeof(gfx_fb), f) != sizeof(gfx_fb) || fclose(f) != 0) {
        perror(path);
        exit(1);
    }
}

static void show(const desktop_state_t* s, const char* name) {
    desktop_render(s);
    save(name);
}

static void load_frame(const char* path, uint8_t* out) {
    FILE* f = fopen(path, "rb");
    if(!f || fread(out, 1, 1024, f) != 1024) {
        fprintf(stderr, "cannot read 1024 B frame from %s\n", path);
        exit(1);
    }
    fclose(f);
}

static void font_sheet(void) {
    static const struct {
        const char* name;
        const uint8_t* font;
    } fonts[] = {
        {"primary helvB08", font_primary},
        {"secondary haxrcorp4089", font_secondary},
        {"mono profont11", font_mono},
        {"title helvB10", font_title},
        {"tiny 4x6", font_tiny},
    };
    gfx_reset_clip();
    gfx_clear(DT_C_PANEL);
    int y = 14;
    for(size_t i = 0; i < sizeof(fonts) / sizeof(fonts[0]); i++) {
        gfx_text(4, y, font_tiny, fonts[i].name, DT_C_TEXT_DIM);
        y += gfx_font_ascent(fonts[i].font) + 3;
        gfx_text(4, y, fonts[i].font, "The quick brown fox jumps over 0123456789", DT_C_TEXT);
        y += 2 - gfx_font_descent(fonts[i].font) + 2;
        gfx_text(4, y + gfx_font_ascent(fonts[i].font), fonts[i].font,
                 "ABCDEFGHIJKLM nopqrstuvwxyz !?.,:;()[]/_-+=%", DT_C_ACCENT);
        y += gfx_font_ascent(fonts[i].font) + 10;
    }
    gfx_text(4, y + 18, font_big_numbers, "12:34", DT_C_TEXT);
    const gfx_icon_t* icons[] = {&icon_dir, &icon_file, &icon_unknown, &icon_subghz, &icon_nfc,
                                 &icon_rfid, &icon_ir, &icon_ibutton, &icon_badusb, &icon_u2f,
                                 &icon_apps, &icon_js, &icon_music, &icon_settings, &icon_back,
                                 &icon_keyboard, &icon_search, &icon_sd, &icon_battery,
                                 &icon_charging, &icon_expansion};
    int x = 90;
    for(size_t i = 0; i < sizeof(icons) / sizeof(icons[0]); i++) {
        if(x + icons[i]->w > GFX_W - 4) {
            x = 90;
            y += 14;
        }
        gfx_icon(x, y + 6, icons[i], DT_C_TEXT);
        x += icons[i]->w + 4;
    }
    save("font_sheet");
}

static void list_folder(desktop_state_t* s, int extra) {
    static const struct {
        const char* name;
        bool dir;
        uint32_t size;
    } files[] = {
        {"Weather_Station.sub", false, 912},
        {"Tesla_Charge_Port_EU_and_AU_With_a_Name_That_Is_Longer_Than_the_Window.sub", false, 18533},
        {"assets", true, 0},
        {"Garage_Door_433.sub", false, 2381},
        {"doorbell.sub", false, 1290444},
        {"notes.txt", false, 47},
        {"playlist", true, 0},
    };
    static dt_files_scan_t scan;
    dt_files_scan_begin(&scan, false, NULL);
    for(size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++)
        dt_files_scan_add(&scan, files[i].name, files[i].dir, files[i].size);
    for(int i = 0; i < extra; i++) {
        char name[32];
        snprintf(name, sizeof(name), "remote_%03d.ir", i);
        dt_files_scan_add(&scan, name, false, 100u + (uint32_t)i * 37u);
    }
    dt_files_scan_end(&scan, &s->files);
    strcpy(s->cwd, "/ext/subghz");
    desktop_files_clamp(s);
}

int main(int argc, char** argv) {
    if(argc != 3) {
        fprintf(stderr, "usage: %s FRAME OUT_DIR\n", argv[0]);
        return 2;
    }
    out_dir = argv[2];
    static desktop_state_t s;
    uint8_t frame[1024];
    load_frame(argv[1], frame);
    desktop_set_colours(DT_ORANGE, 0);
    font_sheet();

    desktop_state_init(&s);
    show(&s, "no_link");

    s.link_up = s.have_frame = true;
    memcpy(s.frame, frame, sizeof(frame));
    s.battery_pct = 76;
    s.battery_health_pct = 98;
    s.battery_cycles = 112;
    s.sd_present = true;
    s.sd_free_mb = 28390;
    s.have_clock = true;
    s.hour = 14;
    s.minute = 32;
    s.input_ready = true;
    list_folder(&s, 0);
    show(&s, "flipper");

    s.focus = DT_FOCUS_FILES;
    s.file_sel = 5;
    desktop_files_clamp(&s);
    strcpy(s.status, "Renamed to Garage_Door_433.sub");
    show(&s, "files");

    s.focus = DT_FOCUS_DOCK;
    s.dock_sel = 2;
    s.status[0] = 0;
    s.charging = true;
    s.battery_pct = 9;
    s.config.clock_12h = true;
    strcpy(s.config.dock[4], "/ext/subghz/Garage_Door_433.sub");
    s.config.dock[5][0] = 0;
    show(&s, "apps");

    s.focus = DT_FOCUS_FILES;
    s.files_large = true;
    list_folder(&s, 300);
    s.file_sel = 21;
    desktop_files_clamp(&s);
    show(&s, "files_large");
    s.file_scroll = s.files.count - 6; /* the rest of them is still to come */
    s.file_sel = s.file_scroll + 2;
    show(&s, "files_loading");
    s.files_large = false;
    list_folder(&s, 0);

    dt_dialog_t* d = &s.dialog;
    d->kind = DT_DIALOG_MENU;
    d->title = "Garage_Door_433.sub";
    static const char* const items[] = {
        "Open", "Rename...", "Delete...", "Put under Apps...", "New folder..."};
    for(d->count = 0; d->count < 5; d->count++) d->item[d->count].label = items[d->count];
    d->sel = 1;
    show(&s, "menu");

    d->title = "Delete this file?";
    strcpy(d->message, "Garage_Door_433.sub");
    d->item[0].label = "Cancel";
    d->item[1].label = "Delete";
    d->count = 2;
    d->sel = 0;
    show(&s, "delete");

    d->kind = DT_DIALOG_TEXT;
    d->title = "Rename to";
    strcpy(d->text, "Garage_Door_433.sub");
    d->cursor = 11;
    show(&s, "rename");
    strcpy(d->text, "A_name_that_goes_on_for_longer_than_there_is_room_in_the_window.sub");
    d->cursor = (int)strlen(d->text);
    show(&s, "rename_long");
    d->kind = DT_DIALOG_NONE;

    s.settings_open = true;
    s.setting_sel = DT_SET_DOCK + 1;
    show(&s, "settings");
    s.settings_open = false;

    s.focus = DT_FOCUS_MIRROR;
    show(&s, "mirror");
    s.frame_orientation = 2;
    show(&s, "mirror_portrait");
    s.focus = DT_FOCUS_FLIPPER;
    show(&s, "flipper_portrait");
    s.frame_orientation = 1;
    show(&s, "flipper_upside_down");
    s.frame_orientation = 0;

    s.locked = true;
    show(&s, "locked");
    s.locked = false;

    desktop_set_colours(0x3a9bff, 0);
    show(&s, "blue");
    desktop_set_colours(0x000000, 0x9a30ff);
    show(&s, "dark");

    dt_files_clear(&s.files);
    return 0;
}
