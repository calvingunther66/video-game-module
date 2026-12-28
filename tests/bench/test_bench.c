// Host tests of the Bench capture core. Run with tests/bench/run.sh.
#include "bench_engine.h"
#include "bench_sigrok.h"
#include "bench_synth.h"
#include "fake_hw.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
// CHECK(condition) or CHECK(condition, format, ...)
#define CHECK(condition, ...)                                           \
    do {                                                                \
        checks++;                                                       \
        if(!(condition)) {                                              \
            failures++;                                                 \
            printf("FAIL %s:%d: %s  ", __func__, __LINE__, #condition); \
            printf(" " __VA_ARGS__);                                    \
            printf("\n");                                               \
        }                                                               \
    } while(0)

static uint32_t seed = 1;
static uint32_t rnd(uint32_t limit) {
    seed = seed * 1103515245u + 12345u;
    return ((seed >> 8) & 0x7FFFFF) % limit;
}

// ---- runs ----------------------------------------------------------------

static void test_run_format(void) {
    const uint32_t counts[] = {1, 31, 32, 127, 128, 16383, 16384, 2097151, 0x7FFFFFFF, 0xFFFFFFFF};
    for(size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
        const BenchRun run = {.value = 0x5A5, .count = counts[i]};
        uint8_t bytes[BENCH_RUN_ENCODED_MAX];
        const size_t size = bench_run_encode(&run, bytes);
        BenchRun back;
        CHECK(size <= sizeof(bytes));
        CHECK(bench_run_decode(bytes, size, &back) == size);
        CHECK(back.value == run.value && back.count == run.count, "%u", counts[i]);
        for(size_t cut = 0; cut < size; cut++) CHECK(bench_run_decode(bytes, cut, &back) == 0);
    }
    const uint8_t endless[] = {0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    BenchRun run;
    CHECK(bench_run_decode(endless, sizeof(endless), &run) == 0);
    const uint8_t nothing[] = {0, 0, 0};
    CHECK(bench_run_decode(nothing, sizeof(nothing), &run) == 0);
}

static void test_run_queue(void) {
    static uint32_t memory[2][BENCH_BLOCK_WORDS];
    uint32_t* blocks[] = {memory[0], memory[1]};
    BenchRuns runs;
    bench_runs_init(&runs, blocks, 2);

    // Against a plain array of samples.
    static uint8_t model[4000000];
    size_t first = 0, last = 0;
    for(int step = 0; step < 20000; step++) {
        const uint32_t action = rnd(10);
        if(action < 6 && last < sizeof(model) - 200) {
            const uint8_t value = rnd(4);
            const uint32_t count = 1 + rnd(rnd(8) ? 5 : 200);
            const bool room = runs.used < runs.capacity;
            const bool ok = bench_runs_push(&runs, value, count);
            if(room) CHECK(ok);
            if(ok) {
                memset(&model[last], value, count);
                last += count;
            }
        } else if(action < 9) {
            BenchRun run;
            const bool ok = bench_runs_pop(&runs, &run);
            CHECK(ok == (first < last));
            for(uint32_t i = 0; ok && i < run.count; i++) {
                if(model[first + i] != run.value) {
                    CHECK(false);
                    return;
                }
            }
            if(ok) first += run.count;
        } else {
            const uint32_t keep = rnd(3000);
            bench_runs_trim(&runs, keep);
            if(last - first > keep) first = last - keep;
        }
        CHECK(runs.samples == last - first);
    }

    bench_runs_clear(&runs);
    CHECK(bench_runs_push(&runs, 5, 3 * BENCH_RUN_COUNT_MAX + 7));
    CHECK(runs.used == 4 && runs.samples == 3ull * BENCH_RUN_COUNT_MAX + 7);
    CHECK(bench_runs_push(&runs, 5, 1) && runs.used == 4);
}

// ---- pin window ----------------------------------------------------------

static void test_window(void) {
    BenchWindow window;
    CHECK(!bench_window_init(&window, 0));
    for(uint16_t channels = 1; channels <= BENCH_CHANNEL_MASK; channels++) {
        CHECK(bench_window_init(&window, channels));
        CHECK(window.base_pin >= 16 && window.base_pin + window.bits <= 32);
        for(int i = 0; i < 20; i++) {
            const uint32_t pins = rnd(1 << 15) << 16;
            const uint32_t raw = (pins >> window.base_pin) & ((1u << window.bits) - 1);
            uint16_t expected = 0;
            for(uint8_t c = 0; c < BENCH_CHANNELS; c++) {
                if((channels & (1 << c)) && (pins & (1u << bench_channel_pin(c)))) {
                    expected |= 1 << c;
                }
            }
            if(bench_window_map(&window, raw) != expected) CHECK(false, "channels %x", channels);
        }
    }
    bench_window_init(&window, 0x001);
    CHECK(window.bits == 1 && window.base_pin == 16);
    bench_window_init(&window, 0x00F);
    CHECK(window.bits == 8);
    bench_window_init(&window, BENCH_CHANNEL_MASK);
    CHECK(window.bits == 16 && window.base_pin == 16);
}

// ---- scanning ------------------------------------------------------------

static void test_scan(void) {
    static uint32_t memory[8][BENCH_BLOCK_WORDS];
    uint32_t* blocks[8];
    for(int i = 0; i < 8; i++) blocks[i] = memory[i];
    static uint32_t words[2048];
    static uint16_t samples[2048 * 32];

    for(int round = 0; round < 3000; round++) {
        const uint16_t channels = 1 + rnd(BENCH_CHANNEL_MASK);
        BenchWindow window;
        bench_window_init(&window, channels);
        const uint32_t per_word = 32 / window.bits;
        const uint32_t word_count = 1 + rnd(200);
        const uint32_t sample_count = word_count * per_word;

        // Pins that hold still for a while, or none at all.
        uint32_t pins = rnd(1 << 14) << 16;
        const uint32_t calm = 1 + rnd(60);
        memset(words, 0, sizeof(words));
        for(uint32_t i = 0; i < sample_count; i++) {
            if(rnd(calm) == 0) pins ^= 1u << (16 + rnd(14));
            const uint32_t raw = (pins >> window.base_pin) & ((1u << window.bits) - 1);
            words[i / per_word] |= raw << (i % per_word * window.bits);
            samples[i] = bench_window_map(&window, raw);
        }

        BenchTrigger trigger = {0};
        for(uint8_t c = 0; c < BENCH_CHANNELS; c++) {
            if(!(channels & (1 << c)) || rnd(3)) continue;
            const uint16_t bit = 1 << c;
            switch(rnd(4)) {
            case 0:
                trigger.level_mask |= bit;
                if(rnd(2)) trigger.level_value |= bit;
                break;
            case 1:
                trigger.rising |= bit;
                break;
            case 2:
                trigger.falling |= bit;
                break;
            default:
                trigger.any_edge |= bit;
                break;
            }
        }
        const uint32_t pre = rnd(3) ? rnd(300) : 0;
        const uint32_t total = rnd(4) ? pre + 1 + rnd(600) : 0;
        const uint32_t skip = rnd(4) ? 0 : rnd(sample_count + 1);

        // The slow and obvious way
        uint32_t from = skip, history = 0, fired = UINT32_MAX;
        if(bench_trigger_is_set(&trigger)) {
            for(uint32_t i = skip; i < sample_count; i++) {
                if(bench_trigger_match(
                       &trigger, i > skip, i > skip ? samples[i - 1] : 0, samples[i])) {
                    fired = i;
                    break;
                }
            }
            if(fired == UINT32_MAX) {
                from = sample_count;
            } else {
                history = fired - skip < pre ? fired - skip : pre;
                from = fired - history;
            }
        }
        uint32_t wanted = sample_count - from;
        if(total && wanted > total) wanted = total;

        BenchRuns runs;
        bench_runs_init(&runs, blocks, 8);
        BenchScan scan;
        bench_scan_init(&scan, &window, &runs, &trigger, pre, total, 0, skip);
        uint32_t used = 0;
        while(used < word_count && scan.state != BenchScanDone) {
            uint32_t chunk = 1 + rnd(40);
            if(chunk > word_count - used) chunk = word_count - used;
            CHECK(bench_scan_feed(&scan, &words[used], chunk) == chunk ||
                  scan.state == BenchScanDone);
            used += chunk;
        }
        if(fired == UINT32_MAX && bench_trigger_is_set(&trigger)) {
            CHECK(scan.state == BenchScanSeek);
            continue;
        }
        CHECK(runs.samples == wanted, "round %d: %u of %u", round, (unsigned)runs.samples, wanted);
        if(fired != UINT32_MAX) {
            CHECK(scan.trigger_index == fired, "round %d", round);
            CHECK(scan.history == history);
        }
        BenchRun run;
        uint32_t position = from;
        while(bench_runs_pop(&runs, &run)) {
            for(uint32_t i = 0; i < run.count; i++, position++) {
                if(position >= sample_count || samples[position] != run.value) {
                    CHECK(false, "round %d sample %u", round, position);
                    return;
                }
            }
        }
    }
}

// ---- signals -------------------------------------------------------------

typedef struct {
    uint16_t value[4096];
    uint32_t count[4096];
    size_t used;
    uint64_t samples;
    double rate;
} Track;

static bool track_sink(void* context, uint16_t value, uint32_t count) {
    Track* track = context;
    if(track->used == 4096) return false;
    track->value[track->used] = value;
    track->count[track->used++] = count;
    track->samples += count;
    return true;
}

static uint16_t track_at(const Track* track, double seconds) {
    uint64_t sample = (uint64_t)(seconds * track->rate + 1e-6) % track->samples;
    size_t i = 0;
    while(sample >= track->count[i]) sample -= track->count[i++];
    return track->value[i];
}

static uint32_t to_pins(uint16_t channels) {
    return bench_channels_to_pins(channels);
}

// A square wave of 1 kHz on channel 0, 10 kHz on channel 1, one pulse of
// 5 us on channel 2 at 20 ms, channel 8 high.
static uint32_t squares(double t) {
    uint16_t value = 0x100;
    if((uint64_t)(t * 2000 + 1e-9) & 1) value |= 1;
    if((uint64_t)(t * 20000 + 1e-9) & 1) value |= 2;
    if(t >= 0.020 && t < 0.020005) value |= 4;
    return to_pins(value) | 3u; // the link pins are never quiet
}

static uint16_t ramp(uint8_t input, double t) {
    return ((uint32_t)(t * 100000) + input * 1000) & 0xFFF;
}

static uint32_t quiet(double t) {
    (void)t;
    return 0;
}

// Runs a capture to its end and compares every sample with the signal.
static void run_capture(BenchConfig config, FakeSignal signal, double first_time, uint64_t expect) {
    BenchStatus status;
    for(int i = 0; i < 400000; i++) {
        fake_advance(0.0005);
        bench_engine_poll();
        bench_engine_status(&status);
        if(status.state == BenchStateDone || status.state == BenchStateFailed) break;
    }
    CHECK(status.state == BenchStateDone, "state %d error %d", status.state, status.error);
    CHECK(status.samples == expect, "%llu", (unsigned long long)status.samples);

    for(int pass = 0; pass < 2; pass++) {
        uint64_t sample = 0;
        BenchRun run;
        while(bench_engine_read(&run, NULL) == BenchReadRun) {
            for(uint32_t i = 0; i < run.count; i++, sample++) {
                const double rate = 256.0 * BENCH_CLK_SYS_HZ /
                                    (uint64_t)(256.0 * BENCH_CLK_SYS_HZ / config.rate + 0.5);
                const double t = first_time + sample / rate;
                uint16_t expected = 0;
                for(uint8_t c = 0; c < BENCH_CHANNELS; c++) {
                    if((config.channels & (1 << c)) &&
                       (signal(t) & (1u << bench_channel_pin(c)))) {
                        expected |= 1 << c;
                    }
                }
                if(run.value != expected) {
                    CHECK(false, "pass %d sample %llu", pass, (unsigned long long)sample);
                    return;
                }
            }
        }
        CHECK(sample == expect, "pass %d: %llu", pass, (unsigned long long)sample);
        if(!config.retain) break;
        bench_engine_rewind();
    }
}

static void test_engine(void) {
    // Live, no trigger, kept
    fake_reset(squares, NULL);
    BenchConfig c = {.channels = 0x107, .rate = 1000000, .samples = 50000, .retain = true};
    CHECK(bench_engine_start(&c) == BenchErrorNone);
    CHECK(fake_led_released());
    run_capture(c, squares, 0, 50000);
    CHECK(!fake_led_released());

    // Live with trigger and history: the pulse at 20 ms, 1 us per sample
    fake_reset(squares, NULL);
    c = (BenchConfig){.channels = 0x007, .rate = 1000000, .samples = 8000, .pre = 3000, .retain = true};
    c.trigger.rising = 4;
    CHECK(bench_engine_start(&c) == BenchErrorNone);
    run_capture(c, squares, 0.020 - 0.003, 8000);
    BenchStatus status;
    bench_engine_status(&status);
    CHECK(status.trigger == 3000 && !status.truncated);

    // Burst, no trigger: 21 Msps, everything in memory
    fake_reset(squares, NULL);
    c = (BenchConfig){.channels = 0x007, .rate = 21000000, .samples = 60000, .retain = true};
    CHECK(bench_engine_start(&c) == BenchErrorNone);
    run_capture(c, squares, 0, 60000);

    // Burst with a hardware trigger, noticed 40 words late
    for(uint32_t late = 1; late < 200; late += 37) {
        fake_reset(squares, NULL);
        fake_trigger_latency(late);
        c = (BenchConfig){
            .channels = 0x007, .rate = 21000000, .samples = 30000, .pre = 10000, .retain = true};
        c.trigger.rising = 4;
        CHECK(bench_engine_start(&c) == BenchErrorNone);
        run_capture(c, squares, 0.020 - 10000 / 21e6, 30000);
        bench_engine_status(&status);
        CHECK(status.trigger == 10000, "late %u: %u", late, (unsigned)status.trigger);
    }

    // Burst, trigger on an edge with a level: channel 1 falls while 0 is high
    fake_reset(squares, NULL);
    c = (BenchConfig){.channels = 0x003, .rate = 42000000, .samples = 20000, .pre = 100, .retain = true};
    c.trigger.falling = 2;
    c.trigger.level_mask = c.trigger.level_value = 1;
    CHECK(bench_engine_start(&c) == BenchErrorNone);
    run_capture(c, squares, 0.0005 - 100 / 42e6, 20000);

    // Trigger in the very first samples: less history than asked for
    fake_reset(squares, NULL);
    c = (BenchConfig){.channels = 0x003, .rate = 42000000, .samples = 9000, .pre = 5000, .retain = true};
    c.trigger.level_mask = 1; // channel 0 low, as it is from the start
    CHECK(bench_engine_start(&c) == BenchErrorNone);
    run_capture(c, squares, 0, 9000);

    // More than memory holds is cut short, and says so
    fake_reset(squares, NULL);
    c = (BenchConfig){.channels = 0x003, .rate = 63000000, .samples = 100000000, .retain = true};
    CHECK(bench_engine_start(&c) == BenchErrorNone);
    run_capture(c, squares, 0, 19 * 1024 * 16);
    bench_engine_status(&status);
    CHECK(status.truncated);

    // A quiet line at 4 Msps for a minute fits
    fake_reset(quiet, NULL);
    c = (BenchConfig){.channels = 0x001, .rate = 200000, .samples = 12000000, .retain = true};
    CHECK(bench_engine_start(&c) == BenchErrorNone);
    run_capture(c, quiet, 0, 12000000);

    // Stop while waiting for a trigger
    fake_reset(quiet, NULL);
    c = (BenchConfig){.channels = 0x001, .rate = 200000, .samples = 1000, .retain = true};
    c.trigger.rising = 1;
    CHECK(bench_engine_start(&c) == BenchErrorNone);
    fake_advance(0.1);
    bench_engine_poll();
    bench_engine_status(&status);
    CHECK(status.state == BenchStateArmed);
    bench_engine_stop();
    bench_engine_status(&status);
    CHECK(status.state == BenchStateDone && status.samples == 0);
    BenchRun run;
    CHECK(bench_engine_read(&run, NULL) == BenchReadEnd);
    bench_engine_reset();
    CHECK(fake_blocks_in_use() == 0);

    // Stop a capture without an end
    fake_reset(squares, NULL);
    c = (BenchConfig){.channels = 0x003, .rate = 100000, .retain = true};
    CHECK(bench_engine_start(&c) == BenchErrorNone);
    for(int i = 0; i < 100; i++) {
        fake_advance(0.001);
        bench_engine_poll();
    }
    bench_engine_stop();
    bench_engine_status(&status);
    CHECK(status.state == BenchStateDone && status.samples > 9900 && status.samples <= 10000);

    // Nobody polls: the ring overruns and it is reported, not hidden
    fake_reset(squares, NULL);
    c = (BenchConfig){.channels = 0x0FF, .rate = 4000000, .samples = 10000000};
    CHECK(bench_engine_start(&c) == BenchErrorNone);
    fake_advance(0.1);
    bench_engine_poll();
    bench_engine_status(&status);
    CHECK(status.state == BenchStateFailed && status.error == BenchErrorOverrun);
}

static void test_engine_errors(void) {
    fake_reset(quiet, ramp);
    BenchConfig c = {0};
    CHECK(bench_engine_start(&c) == BenchErrorConfig);
    c = (BenchConfig){.channels = 1, .rate = 1000};
    c.trigger.rising = 2; // not captured
    CHECK(bench_engine_start(&c) == BenchErrorConfig);
    c = (BenchConfig){.channels = 1, .rate = 1000};
    c.trigger.rising = c.trigger.falling = 1;
    CHECK(bench_engine_start(&c) == BenchErrorConfig);
    c = (BenchConfig){.channels = 1, .rate = 200000000};
    CHECK(bench_engine_start(&c) == BenchErrorRate);
    c = (BenchConfig){.channels = BENCH_CHANNEL_MASK, .rate = 100000000};
    CHECK(bench_engine_start(&c) == BenchErrorRate);
    c = (BenchConfig){.analog = 0xF, .rate = 125001};
    CHECK(bench_engine_start(&c) == BenchErrorRate);
    c = (BenchConfig){.channels = 1, .rate = 1000};
    fake_memory(5);
    CHECK(bench_engine_start(&c) == BenchErrorMemory);
    CHECK(fake_blocks_in_use() == 0);
    fake_memory(20);

    CHECK(bench_engine_real_rate(1, 0, 1000) == 1000);
    CHECK(bench_engine_real_rate(1, 0, 126000000) == 126000000);
    CHECK(bench_engine_real_rate(0, 1, 500000) == 500000);
    CHECK(bench_engine_real_rate(0, 0xF, 125000) == 125000);
    const uint32_t hundred = bench_engine_real_rate(1, 0, 100000000);
    CHECK(hundred > 99800000 && hundred < 100200000, "%u", hundred);
}

static void test_analog(void) {
    fake_reset(squares, ramp);
    BenchConfig c = {.channels = 3, .analog = 0x5, .rate = 100000, .samples = 20000, .pre = 500};
    c.trigger.rising = 1; // at 0.5 ms
    CHECK(bench_engine_start(&c) == BenchErrorNone);
    uint32_t samples = 0;
    uint16_t analog[4];
    BenchRun run;
    for(int i = 0; i < 2000; i++) {
        fake_advance(0.001);
        bench_engine_poll();
        BenchRead got;
        while((got = bench_engine_read(&run, analog)) == BenchReadRun) {
            const double t = samples / 100000.0;
            CHECK(run.count == 1);
            const uint32_t expected = squares(t + 1e-9);
            if(run.value != (((expected >> 16) & 1) | ((expected >> 16) & 2))) {
                CHECK(false, "sample %u", samples);
                return;
            }
            const int error0 = analog[0] - ramp(0, t), error1 = analog[1] - ramp(2, t);
            if((abs(error0) > 1 && abs(error0) < 4000) || (abs(error1) > 1 && abs(error1) < 4000)) {
                CHECK(false, "sample %u: %u %u", samples, analog[0], analog[1]);
                return;
            }
            samples++;
        }
        if(got == BenchReadEnd) break;
    }
    CHECK(samples == 20000, "%u", samples);
    bench_engine_reset();
    CHECK(fake_blocks_in_use() == 0);
}

// ---- the serial protocol --------------------------------------------------

static BenchSigrok server;

static void send(const char* text) {
    bench_sigrok_receive(&server, (const uint8_t*)text, strlen(text));
}

static bool answers(const char* text, const char* expected) {
    char got[64] = {0};
    send(text);
    bench_sigrok_transmit(&server, (uint8_t*)got, sizeof(got) - 1);
    if(strcmp(got, expected) == 0) return true;
    printf("sent %s got '%s'\n", text, got);
    return false;
}

static void setup(uint16_t channels, uint8_t analog, const char* samples, const char* rate) {
    char text[16];
    for(int i = 0; i < BENCH_ANALOG; i++) {
        sprintf(text, "A%d%d\n", (analog >> i) & 1, i);
        CHECK(answers(text, "*"));
    }
    for(int i = 0; i < BENCH_CHANNELS; i++) {
        sprintf(text, "D%d%d\n", (channels >> i) & 1, i);
        CHECK(answers(text, "*"));
    }
    CHECK(answers(samples, "*"));
    CHECK(answers(rate, "*"));
}

// Reads the stream the way the format is described, not the way it is made.
typedef struct {
    uint16_t value[400000];
    uint16_t analog[4][400000];
    uint32_t samples;
    uint32_t bytes;
    uint32_t announced;
    bool ended, aborted;
} Received;
static Received received;

static void receive(uint16_t channels, uint8_t analog, size_t chunk, double pace) {
    memset(&received, 0, sizeof(received));
    static uint8_t data[4000000];
    size_t size = 0;
    for(int idle = 0; idle < 20000;) {
        fake_advance(pace);
        bench_engine_poll();
        const size_t got = bench_sigrok_transmit(&server, &data[size], chunk);
        size += got;
        if(got && data[size - 1] == '+') break;
        if(got && data[size - 1] == '!') break;
        idle = got ? 0 : idle + 1;
    }

    const bool compact = !analog && !(channels & ~0xF);
    size_t i = 0;
    Received* r = &received;
    while(i < size && data[i] >= 0x30) {
        const uint8_t byte = data[i];
        uint32_t repeat = 0;
        if(byte < 0x80) {
            repeat = compact ? (byte - 47) * 8 : byte < 0x50 ? byte - 47 : (byte - 78) * 32;
            i++;
        } else if(compact) {
            repeat = (byte >> 4) & 7;
        }
        for(; repeat; repeat--, r->samples++) {
            r->value[r->samples] = r->value[r->samples - 1];
            for(int a = 0; a < 4; a++) r->analog[a][r->samples] = r->analog[a][r->samples - 1];
        }
        if(byte < 0x80) continue;
        if(compact) {
            r->value[r->samples++] = byte & 0xF;
            i++;
            continue;
        }
        uint16_t value = 0;
        if(channels & 0x7F) value |= data[i++] & 0x7F;
        if(channels & 0x780) value |= (data[i++] & 0x7F) << 7;
        for(int a = 0; a < 4; a++) {
            if(!(analog & (1 << a))) continue;
            r->analog[a][r->samples] = (data[i] & 0x7F) | ((data[i + 1] & 0x7F) << 7);
            i += 2;
        }
        r->value[r->samples++] = value;
    }
    r->bytes = i;
    if(i < size && data[i] == '$') {
        r->ended = true;
        r->announced = atoi((char*)&data[i + 1]);
    }
    r->aborted = i < size && data[i] == '!';
}

static void compare(uint16_t channels, FakeSignal signal, double first, double rate, uint32_t expect) {
    CHECK(received.ended && !received.aborted);
    CHECK(received.announced == received.bytes, "%u %u", received.announced, received.bytes);
    CHECK(received.samples == expect, "%u of %u", received.samples, expect);
    for(uint32_t i = 0; i < received.samples; i++) {
        uint16_t expected = 0;
        for(uint8_t c = 0; c < BENCH_CHANNELS; c++) {
            if((channels & (1 << c)) &&
               (signal(first + i / rate) & (1u << bench_channel_pin(c)))) {
                expected |= 1 << c;
            }
        }
        if(received.value[i] != expected) {
            CHECK(false, "sample %u: %x, not %x", i, received.value[i], expected);
            return;
        }
    }
}

static void test_sigrok(void) {
    fake_reset(squares, ramp);
    bench_sigrok_init(&server);
    CHECK(answers("*", ""));
    CHECK(answers("i\n", "SRPICO,A042D11,02"));
    CHECK(answers("a0\n", "806x0"));
    CHECK(answers("a4\n", ""));
    CHECK(answers("D111\n", ""));
    CHECK(answers("X\n", ""));
    CHECK(answers("this line is much longer than any command\n", ""));
    CHECK(answers("L10\n", "*"));

    // Up to four channels: the compact format
    setup(0x007, 0, "L50000\n", "R1000000\n");
    send("F\n");
    receive(0x007, 0, 512, 0.001);
    compare(0x007, squares, 0, 1e6, 50000);
    CHECK(received.bytes < 6000, "%u bytes", received.bytes);
    CHECK(!bench_sigrok_is_streaming(&server) && fake_blocks_in_use() == 0);

    // All channels
    fake_reset(squares, ramp);
    setup(BENCH_CHANNEL_MASK, 0, "L30000\n", "R2000000\n");
    send("F\n");
    receive(BENCH_CHANNEL_MASK, 0, 64, 0.0005);
    compare(BENCH_CHANNEL_MASK, squares, 0, 2e6, 30000);

    // A capture much longer than the memory, streamed
    fake_reset(squares, ramp);
    setup(0x003, 0, "L400000\n", "R100000\n");
    send("F\n");
    receive(0x003, 0, 64, 0.001);
    compare(0x003, squares, 0, 1e5, 400000);

    // Triggers: the driver sends them right before the start
    fake_reset(squares, ramp);
    setup(0x007, 0, "L10000\n", "R1000000\n");
    CHECK(answers("t204\n", "*"));
    CHECK(answers("t213\n", ""));
    CHECK(answers("p2500\n", "*"));
    send("C\n");
    receive(0x007, 0, 512, 0.001);
    compare(0x007, squares, 0.020 - 0.0025, 1e6, 10000);

    // At a rate where only the hardware can catch it
    fake_reset(squares, ramp);
    setup(0x007, 0, "L20000\n", "R21000000\n");
    CHECK(answers("t204\n", "*"));
    CHECK(answers("p5000\n", "*"));
    send("C\n");
    receive(0x007, 0, 512, 0.0005);
    compare(0x007, squares, 0.020 - 5000 / 21e6, 21e6, 20000);

    // Logic and analog together
    fake_reset(squares, ramp);
    setup(0x07F, 0x9, "L5000\n", "R50000\n");
    send("F\n");
    receive(0x07F, 0x9, 200, 0.0005);
    compare(0x07F, squares, 0, 5e4, 5000);
    for(uint32_t i = 0; i < received.samples; i += 7) {
        const int error = received.analog[3][i] - ramp(3, i / 5e4);
        CHECK(abs(error) <= 2, "sample %u: %u", i, received.analog[3][i]);
    }

    // Analog alone
    fake_reset(squares, ramp);
    setup(0, 0x2, "L5000\n", "R500000\n");
    send("F\n");
    receive(0, 0x2, 512, 0.0005);
    CHECK(received.ended && received.samples == 5000, "%u", received.samples);

    // The stop button: the count still has to come
    fake_reset(squares, ramp);
    setup(0x003, 0, "L1000000\n", "R100000\n");
    send("F\n");
    uint8_t data[512];
    size_t sent = 0;
    for(int i = 0; i < 50; i++) {
        fake_advance(0.001);
        bench_engine_poll();
        sent += bench_sigrok_transmit(&server, data, sizeof(data));
    }
    char expected[16];
    sprintf(expected, "$%u+", (unsigned)sent);
    CHECK(answers("+", expected));
    CHECK(fake_blocks_in_use() == 0);

    // Refused rates come with a reason, short enough for the driver
    CHECK(answers("A10\n", "*") && answers("A11\n", "*"));
    char text[64] = {0};
    send("R500000\n");
    const size_t size = bench_sigrok_transmit(&server, (uint8_t*)text, sizeof(text) - 1);
    CHECK(text[0] == '!' && size < 30, "%s", text);

    // The Flipper has it
    BenchConfig c = {.channels = 1, .rate = 1000, .retain = true};
    CHECK(bench_engine_start(&c) == BenchErrorNone);
    send("*R1000\n");
    memset(text, 0, sizeof(text));
    CHECK(bench_sigrok_transmit(&server, (uint8_t*)text, 30) < 30 && text[0] == '!');
    bench_engine_reset();

    // Garbage must not hurt
    fake_reset(squares, ramp);
    for(int i = 0; i < 200000; i++) {
        const char set[] = "*+iaADLRtpFC\n\n\n0123456789";
        uint8_t byte = rnd(50) ? (uint8_t)set[rnd(sizeof(set) - 1)] : rnd(256);
        bench_sigrok_receive(&server, &byte, 1);
        if(rnd(20) == 0) {
            fake_advance(0.0001);
            bench_engine_poll();
            bench_sigrok_transmit(&server, data, 20 + rnd(200));
        }
    }
    bench_sigrok_disconnect(&server);
    CHECK(fake_blocks_in_use() == 0);
}

// ---- synthesised buses ----------------------------------------------------

static void test_synth(void) {
    static Track track;
    memset(&track, 0, sizeof(track));
    const BenchSynthUart uart = {
        .tx = 0, .baud = 115200, .data_bits = 8, .parity = 'E', .stop_bits = 1, .gap_bits = 20};
    const uint8_t text[] = "Bench \x00\xFF";
    CHECK(bench_synth_uart(&uart, 1000000, text, 8, track_sink, &track));
    track.rate = 1000000;
    for(int i = 0; i < 8; i++) {
        const double start = i * 11 / 115200.0;
        CHECK(track_at(&track, start + 0.5 / 115200) == 0);
        uint8_t byte = 0, ones = 0;
        for(int bit = 0; bit < 8; bit++) {
            const uint8_t level = track_at(&track, start + (bit + 1.5) / 115200);
            byte |= level << bit;
            ones += level;
        }
        CHECK(byte == text[i]);
        CHECK(track_at(&track, start + 9.5 / 115200) == (ones & 1));
        CHECK(track_at(&track, start + 10.5 / 115200) == 1);
    }
    CHECK(!bench_synth_uart(&uart, 200000, text, 8, track_sink, &track));

    memset(&track, 0, sizeof(track));
    const BenchSynthI2c i2c = {.scl = 1, .sda = 2, .address = 0x3C};
    CHECK(bench_synth_i2c(&i2c, text, 3, track_sink, &track));
    uint16_t before = 6;
    int starts = 0, stops = 0, clocks = 0;
    uint32_t bits = 0;
    for(size_t i = 0; i < track.used; i++) {
        const uint16_t now = track.value[i];
        if((before & 2) && (now & 2) && (before & 4) && !(now & 4)) starts++;
        if((before & 2) && (now & 2) && !(before & 4) && (now & 4)) stops++;
        if(!(before & 2) && (now & 2)) {
            if(clocks < 9) bits = (bits << 1) | (now >> 2);
            clocks++;
        }
        before = now;
    }
    CHECK(starts == 1 && stops == 1 && clocks == 4 * 9 + 1, "%d", clocks);
    CHECK(bits == (0x78 << 1), "%x", bits); // address, write, acknowledged

    for(uint8_t mode = 0; mode < 4; mode++) {
        memset(&track, 0, sizeof(track));
        const BenchSynthSpi spi = {.sck = 0, .mosi = 1, .cs = 2, .mode = mode};
        CHECK(bench_synth_spi(&spi, text, 6, track_sink, &track));
        uint8_t got[6] = {0};
        int bit = 0;
        before = track.value[0];
        for(size_t i = 0; i < track.used; i++) {
            const uint16_t now = track.value[i];
            const bool rose = !(before & 1) && (now & 1), fell = (before & 1) && !(now & 1);
            const bool sample = mode == 0 || mode == 3 ? rose : fell;
            if(sample && !(now & 4) && bit < 48) {
                got[bit / 8] = (got[bit / 8] << 1) | ((now >> 1) & 1);
                bit++;
            }
            before = now;
        }
        CHECK(bit == 48 && memcmp(got, text, 6) == 0, "mode %d: %d bits", mode, bit);
    }
}

int main(void) {
    test_run_format();
    test_run_queue();
    test_window();
    test_scan();
    test_engine();
    test_engine_errors();
    test_analog();
    test_sigrok();
    test_synth();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
