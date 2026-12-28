#pragma once
/*
 * VGM Bench: shared types for the logic analyzer, the scope and the signal
 * generator. See documentation in docs/Bench.md.
 *
 * Everything in this directory except bench_hw_rp2040.c, bench_gen_rp2040.c
 * and bench.c is plain C with no Pico SDK or FreeRTOS in it, so tests/bench
 * can build and run it on a computer.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Logic channels, in the order PulseView and the Flipper show them. The RGB
// LED pins come last, so up to eight channels never touch the LED.
//   channel   0   1   2   3   4   5   6   7   8   9  10
//   GPIO     16  17  22  23  26  27  28  29  21  24  25
#define BENCH_CHANNELS     11
#define BENCH_CHANNEL_MASK ((1u << BENCH_CHANNELS) - 1u)
#define BENCH_LED_CHANNELS 0x700u // channels 8-10
#define BENCH_ANALOG       4 // GPIO 26-29
#define BENCH_ANALOG_MASK  ((1u << BENCH_ANALOG) - 1u)

// PicoDVI needs clk_sys at 252 MHz, so every PIO rate divides this.
#define BENCH_CLK_SYS_HZ  252000000u
#define BENCH_CLK_ADC_HZ  48000000u
#define BENCH_MAX_RATE_HZ (BENCH_CLK_SYS_HZ / 2u)
// Eleven channels need 16-bit samples: half the rate for the same bus load.
#define BENCH_MAX_RATE_WIDE_HZ (BENCH_CLK_SYS_HZ / 4u)
#define BENCH_MIN_RATE_HZ      200u
#define BENCH_ADC_MAX_RATE_HZ  500000u // shared between the enabled inputs

// A capture is a list of runs: `count` samples in a row with the same value.
typedef struct {
    uint16_t value; // bit n = logic channel n
    uint32_t count;
} BenchRun;

// A trigger fires on the first sample where every condition holds. Edges
// compare a sample with the one before it.
typedef struct {
    uint16_t level_mask; // channels that must be at a level...
    uint16_t level_value; // ...and which
    uint16_t rising;
    uint16_t falling;
    uint16_t any_edge;
} BenchTrigger;

static inline bool bench_trigger_is_set(const BenchTrigger* t) {
    return (t->level_mask | t->rising | t->falling | t->any_edge) != 0;
}

static inline uint16_t bench_trigger_edges(const BenchTrigger* t) {
    return t->rising | t->falling | t->any_edge;
}
