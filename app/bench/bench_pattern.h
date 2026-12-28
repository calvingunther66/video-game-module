#pragma once
/*
 * Turns runs into what the generator's state machine plays: one word for each
 * step, with the levels of GPIO 16-31 in the low half and the length of the
 * step in PIO cycles, less BENCH_PATTERN_MIN_CYCLES, in the high half.
 *
 * On open-drain channels the levels are pin directions: 1 pulls the line low.
 */
#include "bench_types.h"

#define BENCH_PATTERN_MIN_CYCLES 3u
#define BENCH_PATTERN_MAX_CYCLES (65535u + BENCH_PATTERN_MIN_CYCLES)
#define BENCH_PATTERN_BASE_PIN   16u
// Four PIO cycles a sample, so that a single sample can be a step.
#define BENCH_PATTERN_MAX_RATE_HZ (BENCH_CLK_SYS_HZ / 4u)
#define BENCH_PATTERN_MIN_RATE_HZ 100u

typedef struct {
    uint32_t* words;
    uint32_t capacity;
    uint32_t count;
    uint16_t channels; // the ones that are driven
    bool open_drain;
    uint32_t divider; // clk_sys cycles per PIO cycle, times 256
    uint8_t cycles; // PIO cycles per sample
} BenchPattern;

// Chooses the clock for a rate in samples per second; false when it is out of
// reach. words and capacity are left alone.
bool bench_pattern_init(BenchPattern* pattern, uint16_t channels, bool open_drain, uint32_t rate);
// The rate that comes out.
uint32_t bench_pattern_rate(const BenchPattern* pattern);
// A BenchSynthSink. False when there is no room.
bool bench_pattern_push(void* pattern, uint16_t value, uint32_t count);
