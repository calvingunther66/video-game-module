/*
 * HDMI: core 1 converts the 320x240 8bpp indexed framebuffer that core 0 draws
 * (gfx_fb, see desktop/) to RGB565, one line at a time, just ahead of the TMDS
 * encoder. The 640x480 picture doubles every pixel. Everything core 1 touches
 * lives in SRAM so the scan-out never stalls on XIP flash.
 */
#include <dvi.h>
#include <dvi_serialiser.h>
#include <common_dvi_pin_configs.h>
#include <pico/multicore.h>
#include <hardware/vreg.h>
#include "desktop/gfx.h"
#include "frame.h"

#define FRAME_WIDTH 320
#define FRAME_HEIGHT 240
_Static_assert(GFX_W == FRAME_WIDTH && GFX_H == FRAME_HEIGHT, "framebuffer size");

static struct dvi_inst dvi0;

// TMDS bit clock 252 MHz
// DVDD 1.2V (1.1V seems ok too)
#define VREG_VSEL VREG_VOLTAGE_1_20
#define DVI_TIMING dvi_timing_640x480p_60hz

static __not_in_flash("core1_main") void core1_main() {
    dvi_register_irqs_this_core(&dvi0, DMA_IRQ_0);
    dvi_start(&dvi0);
    dvi_scanbuf_main_16bpp(&dvi0);
    __builtin_unreachable();
}

#define LINE_BUFS 4
static uint16_t linebuf[LINE_BUFS][FRAME_WIDTH];

static void __not_in_flash("fill_line") fill_line(uint16_t* dst, uint y) {
    const uint8_t* src = &gfx_fb[y * GFX_W];
    for(uint x = 0; x < FRAME_WIDTH; x += 4) {
        dst[x + 0] = gfx_palette[src[x + 0]];
        dst[x + 1] = gfx_palette[src[x + 1]];
        dst[x + 2] = gfx_palette[src[x + 2]];
        dst[x + 3] = gfx_palette[src[x + 3]];
    }
}

static void __not_in_flash("core1_scanline_callback") core1_scanline_callback() {
    // Lines 0 and 1 were queued by frame_init() before DVI started.
    static uint scanline = 2;
    uint16_t* bufptr;
    while(queue_try_remove_u32(&dvi0.q_colour_free, &bufptr))
        ;
    bufptr = linebuf[scanline % LINE_BUFS];
    fill_line(bufptr, scanline);
    queue_add_blocking_u32(&dvi0.q_colour_valid, &bufptr);
    scanline = (scanline + 1) % FRAME_HEIGHT;
}

void frame_init() {
    dvi0.timing = &DVI_TIMING;
    dvi0.ser_cfg = picodvi_dvi_cfg;
    dvi0.scanline_callback = core1_scanline_callback;
    dvi_init(&dvi0, next_striped_spin_lock_num(), next_striped_spin_lock_num());

    uint16_t* line0 = linebuf[0];
    uint16_t* line1 = linebuf[1];
    fill_line(line0, 0);
    fill_line(line1, 1);
    queue_add_blocking_u32(&dvi0.q_colour_valid, &line0);
    queue_add_blocking_u32(&dvi0.q_colour_valid, &line1);

    multicore_launch_core1(core1_main);
}

uint32_t frame_get_clock() {
    return DVI_TIMING.bit_clk_khz;
}

uint32_t frame_get_voltage() {
    return VREG_VSEL;
}
