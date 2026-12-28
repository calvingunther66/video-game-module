#include "bench_pattern.h"
#include "bench_window.h"

bool bench_pattern_init(BenchPattern* pattern, uint16_t channels, bool open_drain, uint32_t rate) {
    pattern->count = 0;
    pattern->channels = channels & BENCH_CHANNEL_MASK;
    pattern->open_drain = open_drain;
    if(!pattern->channels || rate < BENCH_PATTERN_MIN_RATE_HZ || rate > BENCH_PATTERN_MAX_RATE_HZ) {
        return false;
    }
    for(uint32_t cycles = 4;; cycles *= 4) {
        const uint64_t pace = (uint64_t)rate * cycles;
        const uint64_t divider = (((uint64_t)BENCH_CLK_SYS_HZ << 8) + pace / 2) / pace;
        if(divider < (65536u << 8)) {
            pattern->divider = divider;
            pattern->cycles = cycles;
            return true;
        }
    }
}

uint32_t bench_pattern_rate(const BenchPattern* pattern) {
    const uint64_t cost = (uint64_t)pattern->divider * pattern->cycles;
    return (((uint64_t)BENCH_CLK_SYS_HZ << 8) + cost / 2) / cost;
}

bool bench_pattern_push(void* context, uint16_t value, uint32_t count) {
    BenchPattern* pattern = context;
    if(pattern->open_drain) value = ~value;
    const uint32_t levels =
        bench_channels_to_pins(value & pattern->channels) >> BENCH_PATTERN_BASE_PIN;
    uint64_t left = (uint64_t)count * pattern->cycles;
    while(left) {
        if(pattern->count == pattern->capacity) return false;
        uint32_t step = left;
        // What stays for the next step must not be too short for one.
        if(left > BENCH_PATTERN_MAX_CYCLES) {
            step = left - BENCH_PATTERN_MAX_CYCLES < BENCH_PATTERN_MIN_CYCLES ?
                       BENCH_PATTERN_MAX_CYCLES - BENCH_PATTERN_MIN_CYCLES :
                       BENCH_PATTERN_MAX_CYCLES;
        }
        pattern->words[pattern->count++] = levels | (step - BENCH_PATTERN_MIN_CYCLES) << 16;
        left -= step;
    }
    return true;
}
