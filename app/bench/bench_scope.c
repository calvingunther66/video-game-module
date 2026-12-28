#include "bench_scope.h"
#include "bench_hw.h"

#include <string.h>

// 4096 conversions fit in two blocks; the ring's length is a power of two.
#define SCOPE_BLOCKS 4u
#define CAPACITY     (SCOPE_BLOCKS * BENCH_BLOCK_WORDS * 2u)
// The oldest conversions may be overwritten while they are copied.
#define MARGIN 512u
// How far a signal has to go to the other side of the level first, so that
// noise doesn't trigger.
#define HYSTERESIS 24

static struct {
    bool running;
    uint8_t inputs;
    uint8_t input_count;
    uint32_t rate;
    uint32_t* blocks[SCOPE_BLOCKS];
} scope;

void bench_scope_stop(void) {
    if(scope.running) bench_hw_adc_stop();
    for(uint8_t i = 0; i < SCOPE_BLOCKS; i++) {
        if(scope.blocks[i]) bench_hw_block_free(scope.blocks[i]);
    }
    memset(&scope, 0, sizeof(scope));
}

bool bench_scope_is_running(void) {
    return scope.running;
}

uint8_t bench_scope_inputs(void) {
    return scope.input_count;
}

uint32_t bench_scope_rate(void) {
    return scope.rate;
}

BenchError bench_scope_start(uint8_t inputs, uint32_t rate) {
    bench_scope_stop();
    bench_engine_reset();
    inputs &= BENCH_ANALOG_MASK;
    if(!inputs) return BenchErrorConfig;
    scope.rate = bench_engine_real_rate(0, inputs, rate);
    if(!scope.rate) return BenchErrorRate;
    scope.inputs = inputs;
    for(uint8_t mask = inputs; mask; mask &= mask - 1) scope.input_count++;
    for(uint8_t i = 0; i < SCOPE_BLOCKS; i++) {
        scope.blocks[i] = bench_hw_block_alloc();
        if(!scope.blocks[i]) {
            bench_scope_stop();
            return BenchErrorMemory;
        }
    }
    const uint64_t conversions = (uint64_t)scope.rate * scope.input_count;
    const BenchHwAdc plan = {
        .inputs = inputs,
        .divider = (((uint64_t)BENCH_CLK_ADC_HZ << 8) + conversions / 2) / conversions,
        .blocks = scope.blocks,
        .block_count = SCOPE_BLOCKS,
    };
    if(bench_hw_adc_start(&plan) != BenchHwOk) {
        bench_scope_stop();
        return BenchErrorBusy;
    }
    scope.running = true;
    return BenchErrorNone;
}

static int32_t value_at(uint64_t conversion) {
    const uint32_t place = conversion % CAPACITY;
    const uint32_t word = place / 2;
    const uint32_t pair = scope.blocks[word / BENCH_BLOCK_WORDS][word % BENCH_BLOCK_WORDS];
    return (place & 1 ? pair >> 16 : pair) & 0xFFF;
}

bool bench_scope_read(const BenchScopeView* view, BenchScopeResult* result, uint8_t* values) {
    memset(result, 0, sizeof(*result));
    if(!scope.running || !view->points || !view->stride || view->pre >= view->points) return false;
    const uint32_t each = scope.input_count;
    const uint32_t span = (uint32_t)view->points * view->stride; // samples
    if((uint32_t)view->points * each > BENCH_SCOPE_POINTS_MAX) return false;
    if(span * each > CAPACITY - MARGIN) return false;
    if(view->source != 0xFF &&
       (view->source >= BENCH_ANALOG || !(scope.inputs & (1u << view->source)))) {
        return false;
    }

    const uint64_t newest = bench_hw_adc_position() / each; // complete samples
    if(newest < span) return true;
    const uint64_t oldest =
        newest * each > CAPACITY - MARGIN ? newest - (CAPACITY - MARGIN) / each : 0;
    const uint32_t before = (uint32_t)view->pre * view->stride;
    uint64_t start = newest - span;

    if(view->source != 0xFF) {
        // Backwards from the last place that a whole view still follows
        uint32_t offset = 0;
        for(uint8_t i = 0; i < view->source; i++) offset += (scope.inputs >> i) & 1;
        const int32_t level = view->level;
        const int32_t sign = view->falling ? -1 : 1;
        uint64_t crossing = 0;
        bool above = false;
        for(uint64_t at = start + before; at > oldest + before; at--) {
            const int32_t height = (value_at(at * each + offset) - level) * sign;
            if(height >= 0) {
                crossing = at;
                above = true;
            } else if(above && height <= -HYSTERESIS) {
                result->triggered = true;
                break;
            }
        }
        if(result->triggered) start = crossing - before;
    }

    for(uint32_t i = 0; i < view->points; i++) {
        for(uint32_t n = 0; n < each; n++) {
            const uint16_t value = value_at((start + (uint64_t)i * view->stride) * each + n);
            *values++ = value;
            *values++ = value >> 8;
        }
    }
    result->ready = true;
    return true;
}
