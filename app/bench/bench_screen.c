/*
 * The big screen's looks: bench_live's picture, drawn on the desktop. Shows on
 * HDMI and in the USB display viewer alike.
 */
#include "bench.h"
#include "bench_live.h"
#include "bench_window.h"
#include "../desktop/assets_gen.h"
#include "../desktop/desktop.h"
#include "../desktop/desktop_view.h"
#include "../desktop/usb_display.h"

#include <stdio.h>
#include <string.h>

#define REFRESH_MS 60
#define WAVE_X     (GFX_W - BENCH_LIVE_POINTS - 4)
#define ROWS_Y     19
#define ROW_H      25
#define WAVE_TOP   4 // in a row
#define WAVE_H     17

static BenchLivePicture shown; // only for the desktop's task

static void format_rate(char* text, size_t size, uint32_t hertz) {
    static const char* const units[] = {"Hz", "kHz", "MHz"};
    uint8_t unit = 0;
    uint32_t thousandths = 0;
    while(hertz >= 1000 && unit < 2) {
        thousandths = hertz % 1000;
        hertz /= 1000;
        unit++;
    }
    if(unit && hertz < 100) {
        const bool tens = hertz >= 10; // three digits in any case
        snprintf(
            text, size, tens ? "%lu.%lu %s" : "%lu.%02lu %s", (unsigned long)hertz,
            (unsigned long)thousandths / (tens ? 100 : 10), units[unit]);
    } else {
        snprintf(text, size, "%lu %s", (unsigned long)hertz, units[unit]);
    }
}

static void render_bar(const BenchLivePicture* p) {
    static const char* const triggers[] = {"no trigger", "rising", "falling"};
    gfx_fill_rect(0, 0, GFX_W, ROWS_Y - 3, DT_C_PANEL);
    gfx_hline(0, ROWS_Y - 3, GFX_W, DT_C_BORDER);
    gfx_text(4, 12, font_title, "VGM Bench", DT_C_ACCENT);

    char text[48];
    if(p->division_us >= 1000) {
        snprintf(text, sizeof(text), "%lu ms/div", (unsigned long)p->division_us / 1000);
    } else {
        snprintf(text, sizeof(text), "%lu us/div", (unsigned long)p->division_us);
    }
    gfx_text(WAVE_X + 26, 12, font_primary, text, DT_C_TEXT);
    if(p->trigger == BenchLiveTriggerOff) {
        snprintf(text, sizeof(text), "%s", triggers[0]);
    } else {
        snprintf(
            text, sizeof(text), "GPIO %u %s", bench_channel_pin(p->selected), triggers[p->trigger]);
    }
    gfx_text(WAVE_X + 84, 12, font_secondary, text, DT_C_TEXT);

    const char* state = "live";
    uint8_t colour = DT_C_OK;
    if(p->busy) {
        state = "in use";
        colour = DT_C_WARN;
    } else if(p->hold) {
        state = "hold";
        colour = DT_C_WARN;
    } else if(p->trigger != BenchLiveTriggerOff) {
        state = p->triggered ? "triggered" : "waiting";
        colour = p->triggered ? DT_C_OK : DT_C_WARN;
    }
    gfx_text(GFX_W - 4 - gfx_text_width(font_primary, state), 12, font_primary, state, colour);
}

static void render_row(const BenchLivePicture* p, uint8_t channel) {
    const int y = ROWS_Y + channel * ROW_H;
    const bool selected = channel == p->selected;
    char text[24];
    if(selected) gfx_fill_rect(0, y, WAVE_X - 1, ROW_H - 1, DT_C_PANEL_ALT);
    snprintf(text, sizeof(text), "GPIO %u", bench_channel_pin(channel));
    gfx_text(4, y + 10, font_primary, text, selected ? DT_C_ACCENT : DT_C_TEXT);
    if(p->count && p->frequency[channel]) {
        format_rate(text, sizeof(text), p->frequency[channel]);
        const size_t used = strlen(text);
        snprintf(text + used, sizeof(text) - used, " %u%%", p->duty[channel]);
        gfx_text_fit(3, y + 21, font_secondary, text, WAVE_X - 4, DT_C_TEXT_DIM);
    }
    if(!p->count) return;

    const uint8_t bit = 1u << channel;
    const uint8_t colour = selected ? DT_C_ACCENT : DT_C_OK;
    const int top = y + WAVE_TOP, bottom = top + WAVE_H - 1;
    bool drawn = false, last = false;
    for(int x = 0; x < BENCH_LIVE_POINTS; x++) {
        const bool high = p->high[x] & bit, low = p->low[x] & bit;
        if(!high && !low) {
            drawn = false;
            continue;
        }
        if((high && low) || (drawn && high != last)) {
            gfx_vline(WAVE_X + x, top, WAVE_H, colour);
        } else {
            gfx_pixel(WAVE_X + x, high ? top : bottom, colour);
        }
        // Both: the next point tells which level goes on.
        last = high && !(low && x + 1 < BENCH_LIVE_POINTS && !(p->high[x + 1] & bit));
        drawn = true;
    }
}

static void render(void) {
    bench_copy_live(&shown);
    const BenchLivePicture* p = &shown;
    gfx_clear(DT_C_BG);
    for(uint8_t i = 0; i <= BENCH_LIVE_DIVISIONS; i++) {
        const int x = WAVE_X + i * BENCH_LIVE_DIVISION;
        const bool at_trigger = p->trigger != BenchLiveTriggerOff && p->triggered &&
                                i * BENCH_LIVE_DIVISION == BENCH_LIVE_TRIGGER;
        for(int y = ROWS_Y; y < ROWS_Y + BENCH_LIVE_CHANNELS * ROW_H; y += at_trigger ? 2 : 5) {
            gfx_pixel(x, y, at_trigger ? DT_C_WARN : DT_C_BORDER);
        }
    }
    for(uint8_t i = 0; i < BENCH_LIVE_CHANNELS; i++) render_row(p, i);
    if(!p->count) {
        gfx_text(
            WAVE_X + 60,
            GFX_H / 2,
            font_primary,
            p->busy ? "Another program uses the analyzer" : "Waiting for the first picture",
            DT_C_TEXT_DIM);
    }
    render_bar(p);
    gfx_text(
        4,
        GFX_H - 4,
        font_secondary,
        "Left, Right: time   Up, Down: pin   Enter: trigger   Space: hold   Esc: close",
        DT_C_TEXT_DIM);
}

static bool key(uint8_t key, bool long_press) {
    (void)long_press;
    switch(key) {
    case USB_DISPLAY_KEY_UP:
        return bench_press_live(BenchLiveKeyUp);
    case USB_DISPLAY_KEY_DOWN:
        return bench_press_live(BenchLiveKeyDown);
    case USB_DISPLAY_KEY_LEFT:
        return bench_press_live(BenchLiveKeyLeft);
    case USB_DISPLAY_KEY_RIGHT:
        return bench_press_live(BenchLiveKeyRight);
    case USB_DISPLAY_KEY_ENTER:
        return bench_press_live(BenchLiveKeyTrigger);
    default:
        return false; // Esc closes
    }
}

static void text(const char* typed) {
    if(strchr(typed, ' ')) bench_press_live(BenchLiveKeyHold);
}

static void click(int x, int y, uint8_t button) {
    (void)x;
    const int row = (y - ROWS_Y) / ROW_H;
    if(y < ROWS_Y || row >= BENCH_LIVE_CHANNELS) return;
    bench_select_live(row);
    if(button == 2) bench_press_live(BenchLiveKeyTrigger);
}

static void wheel(int delta) {
    bench_press_live(delta > 0 ? BenchLiveKeyRight : BenchLiveKeyLeft);
}

static const desktop_view_t view = {
    .render = render,
    .key = key,
    .text = text,
    .click = click,
    .wheel = wheel,
    .closed = bench_close_live,
    .refresh_ms = REFRESH_MS,
};

void bench_live_screen(bool open) {
    if(open) {
        desktop_view_open(&view);
    } else {
        desktop_view_close();
    }
}
