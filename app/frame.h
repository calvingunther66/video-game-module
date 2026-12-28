#pragma once
#include <stdint.h>

/* Starts HDMI: from here on gfx_fb (desktop/gfx.h) is shown. */
void frame_init();

uint32_t frame_get_clock();

uint32_t frame_get_voltage();
