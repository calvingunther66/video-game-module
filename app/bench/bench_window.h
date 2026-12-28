#pragma once
/*
 * Maps logic channels to GPIO pins, and the pin window a PIO state machine
 * samples back to channels.
 *
 * PIO reads neighbouring pins. The window runs from the lowest to the highest
 * pin of the enabled channels, rounded up to 1, 2, 4, 8 or 16 bits so that
 * samples never straddle a 32-bit word. Pins in the window that belong to no
 * enabled channel are dropped by the lookup tables.
 */
#include "bench_types.h"

typedef struct {
    uint8_t base_pin;
    uint8_t bits; // per sample: 1, 2, 4, 8 or 16
    uint16_t low[256]; // window bits 0-7 to channel bits
    uint16_t high[256]; // window bits 8-15 to channel bits
} BenchWindow;

// False when no valid channel is in the mask.
bool bench_window_init(BenchWindow* window, uint16_t channels);

static inline uint16_t bench_window_map(const BenchWindow* window, uint32_t raw) {
    return window->low[raw & 0xFF] | window->high[(raw >> 8) & 0xFF];
}

uint8_t bench_channel_pin(uint8_t channel);
// The GPIO mask (bit n = GPIO n) of a channel mask.
uint32_t bench_channels_to_pins(uint16_t channels);
