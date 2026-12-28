#pragma once
/*
 * The oscilloscope for the Flipper: the ADC fills a ring all the time, and a
 * read copies the newest stretch of it that starts at a trigger.
 */
#include "bench_engine.h"

// The most values in one read, all inputs together.
#define BENCH_SCOPE_POINTS_MAX 2000u

typedef struct {
    uint8_t source; // input 0-3 to trigger on, 0xFF: just the newest samples
    bool falling;
    uint16_t level; // 0-4095
    uint16_t points; // per input
    uint16_t pre; // of these, before the trigger
    uint16_t stride; // take every n-th sample
} BenchScopeView;

typedef struct {
    bool ready; // enough was sampled to fill the view
    bool triggered; // values[pre] is where the level was crossed
} BenchScopeResult;

// rate is per input. Takes all of the engine's memory: ends its capture.
BenchError bench_scope_start(uint8_t inputs, uint32_t rate);
void bench_scope_stop(void);
bool bench_scope_is_running(void);
uint8_t bench_scope_inputs(void); // how many
// The rate that came out
uint32_t bench_scope_rate(void);
// values gets view->points little-endian 16-bit values for each input, the
// inputs taking turns. False for a view that can't be.
bool bench_scope_read(const BenchScopeView* view, BenchScopeResult* result, uint8_t* values);
