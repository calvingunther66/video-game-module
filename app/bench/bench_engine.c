#include "bench_engine.h"
#include "bench_hw.h"

#include <string.h>

// The hardware trigger is noticed late: a few PIO cycles for the comparison
// and up to this long until the interrupt runs. The exact sample is searched
// for within this window afterwards.
#define TRIGGER_LATENCY_US 40u
// Words scanned in one poll, so that other tasks get their turn.
#define POLL_WORDS_MAX 4096u

typedef enum {
    ModeNone,
    ModeLive, // scanned while it is captured
    ModeBurst, // stays raw until the hardware stopped
} Mode;

static struct {
    Mode mode;
    BenchConfig config;
    BenchState state;
    BenchError error;
    bool truncated;
    uint32_t rate;

    uint32_t* blocks[BENCH_MAX_BLOCKS];
    uint8_t block_count;
    uint8_t raw_blocks; // the first ones
    uint8_t adc_blocks; // the next ones; the rest holds runs

    BenchWindow window;
    BenchRuns runs;
    BenchScan scan;
    bool logic; // the logic part of the hardware is in use
    bool adc;
    bool hw_running;
    uint64_t end; // words written, once the hardware stopped
    uint64_t read; // next raw word to scan

    // Burst captures: where the wanted samples are
    bool located;
    uint64_t first_sample;
    uint64_t wanted;
    uint64_t trigger_sample;

    // Reader
    uint32_t cursor; // for retained runs
    BenchRun split; // rest of a run handed out sample by sample
    uint64_t analog_read; // next conversion
    uint64_t analog_left;
    bool analog_ready;
} engine;

static uint8_t count_bits(uint32_t mask) {
    uint8_t count = 0;
    for(; mask; mask &= mask - 1) count++;
    return count;
}

// PIO divider (times 256) and cycles per sample for a rate.
static bool logic_divider(uint32_t rate, uint32_t* divider, uint8_t* cycles) {
    if(rate == 0) return false;
    for(*cycles = 1;; *cycles = 32) {
        const uint64_t ideal =
            (((uint64_t)BENCH_CLK_SYS_HZ << 8) + (uint64_t)rate * *cycles / 2) /
            ((uint64_t)rate * *cycles);
        if(ideal < 256) return false;
        if(ideal < (65536u << 8)) {
            *divider = ideal;
            return true;
        }
        if(*cycles == 32) return false;
    }
}

// ADC divider (times 256) per conversion.
static bool adc_divider(uint32_t rate, uint8_t inputs, uint32_t* divider) {
    const uint64_t conversions = (uint64_t)rate * count_bits(inputs);
    if(conversions == 0 || conversions > BENCH_ADC_MAX_RATE_HZ) return false;
    const uint64_t ideal = (((uint64_t)BENCH_CLK_ADC_HZ << 8) + conversions / 2) / conversions;
    if(ideal >= (65536u << 8)) return false;
    *divider = ideal;
    return true;
}

uint32_t bench_engine_real_rate(uint16_t channels, uint8_t analog, uint32_t rate) {
    channels &= BENCH_CHANNEL_MASK;
    analog &= BENCH_ANALOG_MASK;
    uint32_t divider = 1;
    uint8_t cycles;
    if(rate < BENCH_MIN_RATE_HZ || !(channels | analog)) return 0;
    if(analog && !adc_divider(rate, analog, &divider)) return 0;
    if(!channels) {
        return (((uint64_t)BENCH_CLK_ADC_HZ << 8) + divider / 2) / divider / count_bits(analog);
    }

    BenchWindow window;
    bench_window_init(&window, channels);
    if(rate > (window.bits > 8 ? BENCH_MAX_RATE_WIDE_HZ : BENCH_MAX_RATE_HZ)) return 0;
    if(!logic_divider(rate, &divider, &cycles)) return 0;
    const uint64_t cost = (uint64_t)divider * cycles;
    return (((uint64_t)BENCH_CLK_SYS_HZ << 8) + cost / 2) / cost;
}

uint32_t bench_engine_memory(void) {
    return BENCH_MAX_BLOCKS * BENCH_BLOCK_SIZE;
}

// The ADC's ring wraps by address, so its length must be one of these.
static uint8_t power_of_two(uint8_t blocks) {
    uint8_t power = 1;
    while(power * 2 <= blocks && power < 16) power *= 2;
    return power;
}

static uint32_t per_word(void) {
    return 32u / engine.window.bits;
}

static uint32_t raw_capacity(void) {
    return engine.raw_blocks * BENCH_BLOCK_WORDS;
}

static uint32_t analog_capacity(void) {
    return engine.adc_blocks * BENCH_BLOCK_WORDS * 2u;
}

static void hardware_stop(void) {
    if(engine.logic) {
        engine.end = bench_hw_logic_position();
        bench_hw_logic_stop();
        engine.logic = false;
    }
    if(engine.adc) {
        bench_hw_adc_stop();
        engine.adc = false;
    }
    if(engine.hw_running) {
        engine.hw_running = false;
        if(engine.config.channels & BENCH_LED_CHANNELS) bench_hw_led_release(false);
    }
}

static void engine_fail(BenchError error) {
    hardware_stop();
    engine.state = BenchStateFailed;
    engine.error = error;
}

void bench_engine_reset(void) {
    hardware_stop();
    for(uint8_t i = 0; i < engine.block_count; i++) bench_hw_block_free(engine.blocks[i]);
    memset(&engine, 0, sizeof(engine));
}

static bool blocks_take(uint8_t wanted, uint8_t needed) {
    if(wanted > BENCH_MAX_BLOCKS) wanted = BENCH_MAX_BLOCKS;
    while(engine.block_count < wanted) {
        uint32_t* block = bench_hw_block_alloc();
        if(!block) break;
        engine.blocks[engine.block_count++] = block;
    }
    return engine.block_count >= needed;
}

static BenchHwError logic_start(bool finite, bool trigger, uint64_t post) {
    const BenchTrigger* t = &engine.config.trigger;
    BenchHwLogic plan = {
        .pins = bench_channels_to_pins(engine.config.channels),
        .base_pin = engine.window.base_pin,
        .bits = engine.window.bits,
        .blocks = engine.blocks,
        .block_count = engine.raw_blocks,
        .trigger_edge_pin = -1,
    };
    logic_divider(engine.config.rate, &plan.divider, &plan.cycles);
    if(finite) plan.words = (engine.config.samples + per_word() - 1) / per_word();

    if(trigger) {
        // All conditions at once: the levels right after the edges.
        const uint16_t edges = bench_trigger_edges(t);
        const uint16_t levels = t->level_mask | t->rising | t->falling;
        plan.trigger = true;
        plan.trigger_pins = bench_channels_to_pins(levels);
        plan.trigger_levels =
            bench_channels_to_pins((t->level_value & t->level_mask) | t->rising);
        for(uint8_t i = 0; i < BENCH_CHANNELS; i++) {
            if(edges & (1u << i)) {
                plan.trigger_edge_pin = bench_channel_pin(i);
                break;
            }
        }
        if(engine.config.fill) {
            const uint64_t wait_us = engine.config.pre * 1000000u / engine.rate + 1;
            plan.trigger_after_us = wait_us < 1000 ? wait_us : 1000;
        }
        plan.trigger_post_words = (post + per_word() - 1) / per_word() + 1;
    }
    const BenchHwError error = bench_hw_logic_start(&plan);
    if(error == BenchHwOk) engine.logic = true;
    return error;
}

BenchError bench_engine_start(const BenchConfig* config) {
    bench_engine_reset();
    engine.config = *config;
    BenchConfig* c = &engine.config;
    c->channels &= BENCH_CHANNEL_MASK;
    c->analog &= BENCH_ANALOG_MASK;

    BenchTrigger* t = &c->trigger;
    if(!(c->channels | c->analog)) return BenchErrorConfig;
    // A level and an edge on one channel: the edge says it all.
    t->level_mask &= ~bench_trigger_edges(t);
    if((t->level_mask | bench_trigger_edges(t)) & ~c->channels) return BenchErrorConfig;
    if((t->rising & t->falling) | ((t->rising | t->falling) & t->any_edge)) {
        return BenchErrorConfig;
    }
    if(c->samples && c->pre > c->samples) c->pre = c->samples;
    const bool trigger = bench_trigger_is_set(t);
    if(!trigger) c->pre = 0;

    engine.rate = bench_engine_real_rate(c->channels, c->analog, c->rate);
    if(!engine.rate) return BenchErrorRate;

    if(!blocks_take(BENCH_MAX_BLOCKS, 6)) {
        bench_engine_reset();
        return BenchErrorMemory;
    }
    const uint8_t blocks = engine.block_count;

    bool finite = false;
    uint64_t post = 0;
    engine.mode = ModeLive;
    if(c->channels) {
        bench_window_init(&engine.window, c->channels);
        if(c->analog) {
            engine.raw_blocks = 2;
            engine.adc_blocks = power_of_two(blocks - 4);
        } else if(c->rate > BENCH_LIVE_RATE_HZ && (trigger || c->retain)) {
            engine.mode = ModeBurst;
            engine.raw_blocks = blocks - 1;
        } else if(c->retain) {
            engine.raw_blocks = blocks / 4 < 2 ? 2 : blocks / 4;
        } else {
            engine.raw_blocks = blocks - 2;
        }

        if(engine.mode == ModeBurst) {
            // Two blocks of a triggered ring are being written when it stops.
            const uint64_t room =
                (uint64_t)(raw_capacity() - (trigger ? 2 * BENCH_BLOCK_WORDS + 8 : 0)) *
                per_word();
            if(c->samples == 0 || c->samples > room) {
                engine.truncated = c->samples != 0;
                c->samples = room;
                if(c->pre > room / 2) c->pre = room / 2;
            }
            post = c->samples - c->pre;
        }
        const uint64_t raw_samples = (uint64_t)raw_capacity() * per_word();
        finite = !trigger && c->samples && c->samples <= raw_samples;
    } else {
        engine.adc_blocks = power_of_two(blocks - 1);
    }
    if(c->analog && c->pre > analog_capacity() / count_bits(c->analog) / 2) {
        c->pre = analog_capacity() / count_bits(c->analog) / 2;
    }

    const uint8_t used = engine.raw_blocks + engine.adc_blocks;
    bench_runs_init(&engine.runs, &engine.blocks[used], blocks - used);
    if(c->channels && engine.mode == ModeLive) {
        bench_scan_init(
            &engine.scan, &engine.window, &engine.runs, t, c->pre, c->samples, 0, 0);
        engine.scan.fill = c->fill;
    }

    if(c->channels & BENCH_LED_CHANNELS) bench_hw_led_release(true);
    engine.hw_running = true;
    BenchHwError hw = BenchHwOk;
    if(c->analog) {
        BenchHwAdc plan = {
            .inputs = c->analog,
            .blocks = &engine.blocks[engine.raw_blocks],
            .block_count = engine.adc_blocks,
        };
        adc_divider(c->rate, c->analog, &plan.divider);
        hw = bench_hw_adc_start(&plan);
        engine.adc = hw == BenchHwOk;
    }
    if(c->channels && hw == BenchHwOk) {
        hw = logic_start(finite, trigger && engine.mode == ModeBurst, post);
    }
    if(hw != BenchHwOk) {
        bench_engine_reset();
        return BenchErrorBusy;
    }
    engine.state = trigger ? BenchStateArmed : BenchStateRunning;
    return BenchErrorNone;
}

// Scans raw words up to limit into runs. False when they were overwritten
// before they could be read.
static bool scan_raw(uint64_t limit) {
    const uint32_t capacity = raw_capacity();
    uint32_t budget = POLL_WORDS_MAX;
    while(engine.read < limit && budget && engine.scan.state != BenchScanDone) {
        const uint32_t place = engine.read % capacity;
        const uint32_t offset = place % BENCH_BLOCK_WORDS;
        uint32_t count = BENCH_BLOCK_WORDS - offset;
        if(count > limit - engine.read) count = limit - engine.read;
        if(count > budget) count = budget;
        if(count > 256) count = 256; // so that an overrun is noticed early

        const uint32_t used = bench_scan_feed(
            &engine.scan, &engine.blocks[place / BENCH_BLOCK_WORDS][offset], count);
        if(engine.logic && bench_hw_logic_position() - engine.read > capacity) return false;
        engine.read += used;
        budget -= used;
        if(used < count) break;
    }
    return true;
}

static void poll_live(void) {
    if(!engine.config.channels) {
        // Analog only: the reader takes it straight from the ring.
        if(engine.adc && bench_hw_adc_lost()) engine_fail(BenchErrorOverrun);
        return;
    }

    if(engine.logic && !bench_hw_logic_running()) {
        // A finite capture. Its ADC part goes on until the reader has it.
        engine.end = bench_hw_logic_position();
        bench_hw_logic_stop();
        engine.logic = false;
        if(!engine.adc) hardware_stop();
    }
    const uint64_t limit = engine.logic ? bench_hw_logic_position() : engine.end;
    if((engine.logic && bench_hw_logic_lost()) || (engine.adc && bench_hw_adc_lost()) ||
       !scan_raw(limit)) {
        engine_fail(BenchErrorOverrun);
        return;
    }

    if(engine.scan.state == BenchScanAccept) engine.state = BenchStateRunning;
    const bool full = engine.config.retain && engine.scan.state == BenchScanAccept &&
                      engine.runs.capacity - engine.runs.used < 40;
    if(full) engine.truncated = true;
    if(engine.scan.state == BenchScanDone || full) {
        if(engine.logic) {
            bench_hw_logic_stop();
            engine.logic = false;
        }
        if(!engine.adc) {
            hardware_stop();
            engine.state = BenchStateDone;
        }
    } else if(!engine.hw_running && engine.read >= engine.end) {
        engine.state = BenchStateDone;
    }
}

// Finds the wanted samples of a burst capture once the hardware stopped.
static void burst_locate(void) {
    const uint32_t samples = per_word();
    const uint64_t oldest = engine.end > raw_capacity() ? engine.end - raw_capacity() : 0;
    uint64_t trigger_word = 0;
    uint64_t first = 0;

    if(bench_trigger_is_set(&engine.config.trigger) && bench_hw_logic_triggered(&trigger_word)) {
        const uint64_t latency =
            (uint64_t)engine.rate * TRIGGER_LATENCY_US / 1000000u / samples + 4;
        uint64_t from = trigger_word > latency ? trigger_word - latency : 0;
        if(from < oldest) from = oldest;
        // Not an edge from before the hardware started to watch.
        const uint64_t filled = engine.config.fill ? engine.config.pre / samples : 0;
        if(from < filled) from = filled < trigger_word ? filled : trigger_word;
        uint64_t to = trigger_word + 4;
        if(to > engine.end) to = engine.end;

        bench_scan_init(
            &engine.scan,
            &engine.window,
            &engine.runs,
            &engine.config.trigger,
            0,
            1,
            from * samples,
            0);
        engine.read = from;
        while(engine.read < to && engine.scan.state == BenchScanSeek) {
            const uint64_t before = engine.read;
            scan_raw(to);
            if(engine.read == before) break;
        }
        // A pulse the samples missed was still seen by the hardware.
        engine.trigger_sample = engine.scan.state == BenchScanSeek ? trigger_word * samples :
                                                                     engine.scan.trigger_index;
        bench_runs_clear(&engine.runs);
        first = engine.trigger_sample > engine.config.pre ?
                    engine.trigger_sample - engine.config.pre :
                    0;
        if(first < oldest * samples) first = oldest * samples;
    }

    engine.first_sample = first;
    engine.wanted = engine.end * samples - first;
    if(engine.config.samples && engine.wanted > engine.config.samples) {
        engine.wanted = engine.config.samples;
    }
    engine.located = true;
}

static void burst_rewind(void) {
    bench_runs_clear(&engine.runs);
    bench_scan_init(
        &engine.scan,
        &engine.window,
        &engine.runs,
        NULL,
        0,
        engine.wanted,
        engine.first_sample,
        engine.first_sample % per_word());
    engine.scan.index -= engine.scan.skip;
    engine.read = engine.first_sample / per_word();
}

static void poll_burst(void) {
    if(!engine.logic) return;
    uint64_t position;
    if(engine.state == BenchStateArmed && bench_hw_logic_triggered(&position)) {
        engine.state = BenchStateRunning;
    }
    if(bench_hw_logic_running()) {
        if(bench_hw_logic_lost()) engine_fail(BenchErrorOverrun);
        return;
    }
    engine.end = bench_hw_logic_position();
    burst_locate();
    hardware_stop();
    burst_rewind();
    engine.state = BenchStateDone;
}

void bench_engine_poll(void) {
    if(engine.state == BenchStateIdle || engine.state == BenchStateFailed) return;
    if(engine.mode == ModeLive) {
        poll_live();
    } else {
        poll_burst();
    }
}

void bench_engine_stop(void) {
    if(engine.state != BenchStateArmed && engine.state != BenchStateRunning) return;
    if(engine.mode == ModeLive && engine.config.channels) {
        poll_live();
        hardware_stop();
        engine.end = engine.read; // take what was scanned
        if(engine.state == BenchStateFailed) return;
        if(engine.scan.state == BenchScanSeek) bench_runs_clear(&engine.runs);
        engine.scan.state = BenchScanDone;
        engine.state = BenchStateDone;
    } else {
        // Nothing usable: the hardware had not finished.
        hardware_stop();
        engine.wanted = 0;
        engine.scan.state = BenchScanDone;
        engine.state = BenchStateDone;
    }
}

void bench_engine_status(BenchStatus* status) {
    memset(status, 0, sizeof(*status));
    status->state = engine.state;
    status->error = engine.error;
    status->truncated = engine.truncated;
    status->rate = engine.rate;
    if(engine.mode == ModeBurst) {
        if(engine.state == BenchStateDone) {
            status->samples = engine.wanted;
            status->trigger = engine.trigger_sample - engine.first_sample;
        }
    } else if(engine.config.channels) {
        status->samples = engine.scan.accepted;
        status->trigger = engine.scan.history;
    }
}

bool bench_engine_is_active(void) {
    return engine.state == BenchStateArmed || engine.state == BenchStateRunning;
}

void bench_engine_rewind(void) {
    if(!engine.config.retain) return;
    engine.cursor = 0;
    if(engine.mode == ModeBurst && engine.state == BenchStateDone && engine.wanted) burst_rewind();
}

static BenchRead read_logic(BenchRun* run) {
    if(engine.state == BenchStateArmed || engine.state == BenchStateIdle) return BenchReadWait;

    if(engine.mode == ModeBurst) {
        if(engine.state != BenchStateDone) return BenchReadWait;
        while(!bench_runs_pop(&engine.runs, run)) {
            if(engine.scan.state == BenchScanDone || engine.wanted == 0) return BenchReadEnd;
            const uint64_t before = engine.read;
            scan_raw(engine.end);
            if(engine.read == before) return BenchReadEnd;
        }
        return BenchReadRun;
    }

    const bool found = engine.config.retain ? bench_runs_get(&engine.runs, engine.cursor, run) :
                                              bench_runs_pop(&engine.runs, run);
    if(found) {
        if(engine.config.retain) {
            // The last run may still grow.
            if(engine.cursor + 1 == engine.runs.used && bench_engine_is_active()) {
                return BenchReadWait;
            }
            engine.cursor++;
        }
        return BenchReadRun;
    }
    if(engine.scan.state == BenchScanDone || !bench_engine_is_active()) return BenchReadEnd;
    return BenchReadWait;
}

static BenchRead read_analog(BenchRun* run, uint16_t* analog) {
    const uint8_t inputs = count_bits(engine.config.analog);
    if(engine.state == BenchStateArmed || !engine.adc) {
        return engine.state == BenchStateArmed ? BenchReadWait : BenchReadEnd;
    }
    if(!engine.analog_ready) {
        const uint64_t first = engine.config.channels ?
                                   engine.scan.trigger_index - engine.scan.history :
                                   0;
        engine.analog_read = first * inputs;
        engine.analog_left = engine.config.samples ? engine.config.samples : UINT64_MAX;
        engine.analog_ready = true;
    }
    if(engine.analog_left == 0) {
        hardware_stop();
        engine.state = BenchStateDone;
        return BenchReadEnd;
    }

    if(bench_hw_adc_position() < engine.analog_read + inputs) return BenchReadWait;
    if(engine.config.channels && engine.split.count == 0) {
        const BenchRead got = read_logic(&engine.split);
        if(got != BenchReadRun) return got;
    }

    const uint32_t capacity = analog_capacity();
    for(uint8_t i = 0; i < inputs; i++) {
        const uint32_t place = (engine.analog_read + i) % capacity;
        const uint32_t word = place / 2;
        const uint32_t pair =
            engine.blocks[engine.raw_blocks + word / BENCH_BLOCK_WORDS][word % BENCH_BLOCK_WORDS];
        analog[i] = (place & 1 ? pair >> 16 : pair) & 0xFFF;
    }
    if(bench_hw_adc_position() - engine.analog_read > capacity) {
        engine_fail(BenchErrorOverrun);
        return BenchReadEnd;
    }
    engine.analog_read += inputs;
    engine.analog_left--;
    run->value = engine.split.value;
    run->count = 1;
    if(engine.split.count) engine.split.count--;
    return BenchReadRun;
}

BenchRead bench_engine_read(BenchRun* run, uint16_t* analog) {
    if(engine.state == BenchStateFailed) return BenchReadEnd;
    return engine.config.analog ? read_analog(run, analog) : read_logic(run);
}
