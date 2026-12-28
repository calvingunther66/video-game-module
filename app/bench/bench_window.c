#include "bench_window.h"

#include <string.h>

static const uint8_t channel_pins[BENCH_CHANNELS] = {16, 17, 22, 23, 26, 27, 28, 29, 21, 24, 25};

uint8_t bench_channel_pin(uint8_t channel) {
    return channel < BENCH_CHANNELS ? channel_pins[channel] : 0xFF;
}

uint32_t bench_channels_to_pins(uint16_t channels) {
    uint32_t pins = 0;
    for(uint8_t i = 0; i < BENCH_CHANNELS; i++) {
        if(channels & (1u << i)) pins |= 1u << channel_pins[i];
    }
    return pins;
}

bool bench_window_init(BenchWindow* window, uint16_t channels) {
    memset(window, 0, sizeof(*window));
    channels &= BENCH_CHANNEL_MASK;
    if(!channels) return false;

    uint8_t first = 0xFF, last = 0;
    for(uint8_t i = 0; i < BENCH_CHANNELS; i++) {
        if(!(channels & (1u << i))) continue;
        if(channel_pins[i] < first) first = channel_pins[i];
        if(channel_pins[i] > last) last = channel_pins[i];
    }

    uint8_t bits = 1;
    while(bits < last - first + 1) bits *= 2;
    // 16 bits from GPIO 16 end at GPIO 31. Starting any higher would wrap to
    // GPIO 0 and 1, the link to the Flipper, which never holds still.
    if(first + bits > 32) first = 32 - bits;
    window->base_pin = first;
    window->bits = bits;

    for(uint8_t i = 0; i < BENCH_CHANNELS; i++) {
        if(!(channels & (1u << i))) continue;
        const uint8_t bit = channel_pins[i] - first;
        uint16_t* table = bit < 8 ? window->low : window->high;
        for(size_t raw = 0; raw < 256; raw++) {
            if(raw & (1u << (bit & 7))) table[raw] |= 1u << i;
        }
    }
    return true;
}
