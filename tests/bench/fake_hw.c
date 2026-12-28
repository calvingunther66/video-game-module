#include "fake_hw.h"
#include "bench_runs.h"
#include "bench_window.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static FakeSignal signal_at;
static FakeAnalog analog_at;
static double now;
static uint8_t blocks_free = 20, blocks_used;
static uint32_t latency = 3;
static bool led_released;
static int led_users;

static struct {
    bool active, running, triggered, saw_other;
    BenchHwLogic plan;
    double start, rate;
    uint64_t words, stop_at, trigger_word, fire_at;
    uint64_t pending_fire;
    bool firing;
} logic;

static struct {
    bool active;
    BenchHwAdc plan;
    double start, rate;
    uint64_t count;
} adc;

static struct {
    bool active, loop;
    BenchPattern plan;
    uint32_t pins;
    double start, length; // of one pass, in seconds
    double cycle;
    uint32_t step; // the last lookup, times mostly go up
    double step_start;
} play;
static struct {
    uint32_t frequency;
    uint16_t duty;
} pwm[30];

void fake_reset(FakeSignal signal, FakeAnalog analog) {
    signal_at = signal;
    analog_at = analog;
    now = 0;
    blocks_free = 20;
    latency = 3;
    memset(&logic, 0, sizeof(logic));
    memset(&adc, 0, sizeof(adc));
    memset(&play, 0, sizeof(play));
    memset(pwm, 0, sizeof(pwm));
}
double fake_now(void) {
    return now;
}
void fake_memory(uint8_t blocks) {
    blocks_free = blocks;
}
uint8_t fake_blocks_in_use(void) {
    return blocks_used;
}
void fake_trigger_latency(uint32_t words) {
    latency = words;
}
bool fake_led_released(void) {
    return led_released;
}

// The outside's levels with the generator's on top
static uint32_t levels_at(double seconds) {
    uint32_t pins = signal_at(seconds);
    for(uint8_t pin = 0; pin < 30; pin++) {
        if(!pwm[pin].frequency) continue;
        const double phase = seconds * pwm[pin].frequency;
        const bool high = (phase - (uint64_t)phase) * 1000 < pwm[pin].duty;
        pins = (pins & ~(1u << pin)) | (uint32_t)high << pin;
    }
    if(!play.active || seconds < play.start) return pins;
    double t = seconds - play.start;
    if(play.loop) t -= (uint64_t)(t / play.length) * play.length;
    if(t < play.step_start) play.step = play.step_start = 0;
    uint32_t word;
    while(true) {
        word = play.plan.words[play.step];
        const double length = ((word >> 16) + BENCH_PATTERN_MIN_CYCLES) * play.cycle;
        if(t < play.step_start + length || play.step + 1 == play.plan.count) break;
        play.step++;
        play.step_start += length;
    }
    const uint32_t bits = (word & 0xFFFF) << BENCH_PATTERN_BASE_PIN;
    return play.plan.open_drain ? pins & ~bits : (pins & ~play.pins) | bits;
}

static void logic_run(void) {
    if(!logic.running) return;
    const uint32_t per_word = 32 / logic.plan.bits;
    const uint32_t mask = logic.plan.bits == 32 ? ~0u : (1u << logic.plan.bits) - 1;
    const uint64_t due = (now - logic.start) * logic.rate / per_word;
    while(logic.words < due) {
        uint32_t word = 0;
        for(uint32_t i = 0; i < per_word; i++) {
            const uint64_t sample = logic.words * per_word + i;
            const uint32_t pins = levels_at(logic.start + sample / logic.rate);
            word |= ((pins >> logic.plan.base_pin) & mask) << (i * logic.plan.bits);
            const double watched = sample / logic.rate * 1e6 - logic.plan.trigger_after_us;
            if(logic.plan.trigger && !logic.firing && watched >= 0) {
                const int8_t edge = logic.plan.trigger_edge_pin;
                const bool any = edge >= 0 && !(logic.plan.trigger_pins & (1u << edge));
                bool levels = (pins & logic.plan.trigger_pins) == logic.plan.trigger_levels;
                static uint32_t first_level;
                if(watched * logic.rate < 1e6) first_level = pins;
                if(edge >= 0) {
                    const uint32_t bit = 1u << edge;
                    const uint32_t want = any ? ~first_level & bit : logic.plan.trigger_levels & bit;
                    if((pins & bit) != want) logic.saw_other = true;
                    levels = levels && logic.saw_other && (pins & bit) == want;
                }
                if(levels) {
                    logic.firing = true;
                    logic.fire_at = logic.words + latency;
                }
            }
        }
        const uint32_t place = logic.words % (logic.plan.block_count * BENCH_BLOCK_WORDS);
        logic.plan.blocks[place / BENCH_BLOCK_WORDS][place % BENCH_BLOCK_WORDS] = word;
        logic.words++;
        if(logic.firing && !logic.triggered && logic.words >= logic.fire_at) {
            logic.triggered = true;
            logic.trigger_word = logic.words;
            // Whole blocks only, like the DMA list.
            logic.stop_at =
                (logic.words + logic.plan.trigger_post_words + BENCH_BLOCK_WORDS) /
                BENCH_BLOCK_WORDS * BENCH_BLOCK_WORDS;
        }
        if((logic.plan.words && logic.words == logic.plan.words) ||
           (logic.triggered && logic.words == logic.stop_at)) {
            logic.running = false;
            return;
        }
    }
}

static void adc_run(void) {
    if(!adc.active) return;
    uint8_t inputs[4], count = 0;
    for(uint8_t i = 0; i < 4; i++) {
        if(adc.plan.inputs & (1 << i)) inputs[count++] = i;
    }
    const uint64_t due = (now - adc.start) * adc.rate;
    for(; adc.count < due; adc.count++) {
        const uint32_t place = adc.count % (adc.plan.block_count * BENCH_BLOCK_WORDS * 2);
        uint16_t* block = (uint16_t*)adc.plan.blocks[place / 2 / BENCH_BLOCK_WORDS];
        block[place % (BENCH_BLOCK_WORDS * 2)] =
            analog_at(inputs[adc.count % count], adc.start + adc.count / adc.rate);
    }
}

void fake_advance(double seconds) {
    now += seconds;
    logic_run();
    adc_run();
}

BenchHwError bench_hw_logic_start(const BenchHwLogic* plan) {
    assert(!logic.active);
    memset(&logic, 0, sizeof(logic));
    logic.active = logic.running = true;
    logic.plan = *plan;
    logic.start = now;
    logic.rate = 256.0 * BENCH_CLK_SYS_HZ / plan->divider / plan->cycles;
    assert(plan->words <= plan->block_count * BENCH_BLOCK_WORDS);
    return BenchHwOk;
}
void bench_hw_logic_stop(void) {
    assert(logic.active);
    logic.active = logic.running = false;
}
uint64_t bench_hw_logic_position(void) {
    return logic.words;
}
bool bench_hw_logic_running(void) {
    return logic.running;
}
bool bench_hw_logic_lost(void) {
    return false;
}
bool bench_hw_logic_triggered(uint64_t* position) {
    *position = logic.trigger_word;
    return logic.triggered;
}

BenchHwError bench_hw_adc_start(const BenchHwAdc* plan) {
    assert(!adc.active);
    memset(&adc, 0, sizeof(adc));
    adc.active = true;
    adc.plan = *plan;
    adc.start = now;
    adc.rate = 256.0 * BENCH_CLK_ADC_HZ / plan->divider;
    return BenchHwOk;
}
void bench_hw_adc_stop(void) {
    assert(adc.active);
    adc.active = false;
}
uint64_t bench_hw_adc_position(void) {
    return adc.count;
}
bool bench_hw_adc_active(void) {
    return adc.active;
}
bool bench_hw_adc_lost(void) {
    return false;
}

uint32_t* bench_hw_block_alloc(void) {
    if(!blocks_free) return NULL;
    blocks_free--;
    blocks_used++;
    uint32_t* block = malloc(BENCH_BLOCK_SIZE);
    memset(block, 0xAA, BENCH_BLOCK_SIZE);
    return block;
}
void bench_hw_block_free(uint32_t* block) {
    free(block);
    blocks_free++;
    blocks_used--;
}
void bench_hw_led_release(bool released) {
    led_users += released ? 1 : -1;
    assert(led_users >= 0);
    led_released = led_users != 0;
}

BenchHwError bench_hw_pattern_start(const BenchPattern* pattern, bool loop) {
    assert(!play.active && pattern->count);
    memset(&play, 0, sizeof(play));
    play.active = true;
    play.loop = loop;
    play.plan = *pattern;
    play.pins = bench_channels_to_pins(pattern->channels);
    play.start = now;
    play.cycle = pattern->divider / 256.0 / BENCH_CLK_SYS_HZ;
    for(uint32_t i = 0; i < pattern->count; i++) {
        play.length += ((pattern->words[i] >> 16) + BENCH_PATTERN_MIN_CYCLES) * play.cycle;
    }
    return BenchHwOk;
}
void bench_hw_pattern_stop(void) {
    play.active = false;
}
bool bench_hw_pattern_running(void) {
    return play.active && (play.loop || now < play.start + play.length);
}
bool fake_generating(void) {
    return play.active;
}
bool bench_hw_pwm_start(uint8_t pin, uint32_t* frequency, uint16_t duty) {
    if(pin == 24 || pin == 25 || *frequency < 16) return false;
    if(pwm[pin ^ 1].frequency && pwm[pin ^ 1].frequency != *frequency) return false;
    pwm[pin].frequency = *frequency;
    pwm[pin].duty = duty;
    return true;
}
void bench_hw_pwm_stop(uint8_t pin) {
    pwm[pin].frequency = 0;
}
uint32_t fake_pwm(uint8_t pin, uint16_t* duty) {
    *duty = pwm[pin].duty;
    return pwm[pin].frequency;
}
static uint8_t patterns;
uint32_t* bench_hw_pattern_alloc(uint32_t words) {
    patterns++;
    return malloc(words * 4);
}
void bench_hw_pattern_free(uint32_t* words) {
    patterns--;
    free(words);
}
uint8_t fake_patterns_in_use(void) {
    return patterns;
}
