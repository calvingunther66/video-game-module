#include "bench_job.h"
#include "bench_live.h"
#include "bench_engine.h"
#include "bench_hw.h"
#include "bench_pattern.h"
#include "bench_scope.h"
#include "bench_synth.h"
#include "bench_window.h"

#include <string.h>

#define PATTERN_WORDS_MAX 4096u
#define PATTERN_WORDS_MIN 1024u

static struct {
    bool logic; // the engine has a capture of ours
    uint16_t next_part;
    BenchRun pushed_back; // a run that didn't fit in the last part
    BenchPattern pattern;
    bool pattern_lent; // the LED
    uint16_t pwm; // channels
} job;

typedef struct {
    const uint8_t* at;
    size_t left;
    bool bad;
} Reader;

typedef struct {
    uint8_t* data;
    size_t size;
} Writer;

static uint32_t get(Reader* in, uint8_t size) {
    if(in->left < size) {
        in->bad = true;
        in->left = 0;
        return 0;
    }
    uint32_t value = 0;
    for(uint8_t i = 0; i < size; i++) value |= (uint32_t)in->at[i] << (8 * i);
    in->at += size;
    in->left -= size;
    return value;
}

static void put(Writer* out, uint64_t value, uint8_t size) {
    for(uint8_t i = 0; i < size; i++) out->data[out->size++] = value >> (8 * i);
}

static uint8_t status_of(BenchError error) {
    switch(error) {
    case BenchErrorNone:
        return BenchJobOk;
    case BenchErrorConfig:
        return BenchJobBadRequest;
    case BenchErrorRate:
        return BenchJobBadRate;
    case BenchErrorMemory:
        return BenchJobNoMemory;
    default:
        return BenchJobBusy;
    }
}

// ---- logic ---------------------------------------------------------------

static uint8_t logic_start(Reader* in, Writer* out, bool usb) {
    BenchConfig config = {.retain = true};
    config.channels = get(in, 2);
    config.rate = get(in, 4);
    config.samples = get(in, 4);
    config.pre = get(in, 4);
    config.trigger.level_mask = get(in, 2);
    config.trigger.level_value = get(in, 2);
    config.trigger.rising = get(in, 2);
    config.trigger.falling = get(in, 2);
    config.trigger.any_edge = get(in, 2);
    if(in->bad || in->left) return BenchJobBadRequest;
    if(usb) return BenchJobBusy;
    bench_live_yield();
    bench_scope_stop();
    const BenchError error = bench_engine_start(&config);
    job.logic = error == BenchErrorNone;
    job.next_part = 0;
    if(job.logic) put(out, bench_engine_real_rate(config.channels, 0, config.rate), 4);
    return status_of(error);
}

static uint8_t logic_status(Writer* out) {
    BenchStatus status = {0};
    if(job.logic) bench_engine_status(&status);
    put(out, status.state, 1);
    put(out, status.error, 1);
    put(out, status.truncated, 1);
    put(out, status.rate, 4);
    put(out, status.samples, 8);
    put(out, status.trigger, 8);
    return BenchJobOk;
}

static bool next_run(BenchRun* run) {
    if(job.pushed_back.count) {
        *run = job.pushed_back;
        job.pushed_back.count = 0;
        return true;
    }
    return bench_engine_read(run, NULL) == BenchReadRun;
}

static uint8_t logic_read(Reader* in, Writer* out, size_t cap) {
    const uint16_t part = get(in, 2);
    if(in->bad || in->left) return BenchJobBadRequest;
    BenchStatus status;
    bench_engine_status(&status);
    if(!job.logic || status.state != BenchStateDone) return BenchJobBadState;
    if(part == 0) {
        bench_engine_rewind();
        job.pushed_back.count = 0;
    } else if(part != job.next_part) {
        return BenchJobBadState;
    }
    job.next_part = part + 1;

    put(out, part, 2);
    const size_t more_at = out->size;
    put(out, 0, 1);
    BenchRun run, following;
    while(out->size + BENCH_RUN_ENCODED_MAX <= cap) {
        if(!next_run(&run)) return BenchJobOk;
        // The engine splits long runs; the link format takes them whole.
        while(next_run(&following)) {
            if(following.value != run.value || run.count + following.count < run.count) {
                job.pushed_back = following;
                break;
            }
            run.count += following.count;
        }
        out->size += bench_run_encode(&run, out->data + out->size);
    }
    if(!job.pushed_back.count && next_run(&run)) job.pushed_back = run;
    out->data[more_at] = job.pushed_back.count != 0;
    return BenchJobOk;
}

// ---- scope ---------------------------------------------------------------

static uint8_t scope_start(Reader* in, Writer* out, bool usb) {
    const uint8_t inputs = get(in, 1);
    const uint32_t rate = get(in, 4);
    if(in->bad || in->left) return BenchJobBadRequest;
    if(usb) return BenchJobBusy;
    bench_live_yield();
    job.logic = false;
    const BenchError error = bench_scope_start(inputs, rate);
    if(error == BenchErrorNone) put(out, bench_scope_rate(), 4);
    return status_of(error);
}

static uint8_t scope_read(Reader* in, Writer* out, size_t cap) {
    BenchScopeView view;
    view.source = get(in, 1);
    view.falling = get(in, 1);
    view.level = get(in, 2);
    view.points = get(in, 2);
    view.pre = get(in, 2);
    view.stride = get(in, 2);
    if(in->bad || in->left) return BenchJobBadRequest;
    if(!bench_scope_is_running()) return BenchJobBadState;

    const size_t size = (size_t)view.points * bench_scope_inputs() * 2;
    if(out->size + 1 + size > cap) return BenchJobBadRequest;
    BenchScopeResult result;
    if(!bench_scope_read(&view, &result, out->data + out->size + 1)) return BenchJobBadRequest;
    put(out, (result.ready ? 1 : 0) | (result.triggered ? 2 : 0), 1);
    if(result.ready) out->size += size;
    return BenchJobOk;
}

// ---- generator -----------------------------------------------------------

static void pattern_stop(void) {
    bench_hw_pattern_stop();
    if(job.pattern.words) bench_hw_pattern_free(job.pattern.words);
    if(job.pattern_lent) bench_hw_led_release(false);
    job.pattern_lent = false;
    memset(&job.pattern, 0, sizeof(job.pattern));
}

static void pwm_stop(uint16_t channels) {
    channels &= job.pwm;
    for(uint8_t i = 0; i < BENCH_CHANNELS; i++) {
        if(!(channels & (1u << i))) continue;
        bench_hw_pwm_stop(bench_channel_pin(i));
        if(BENCH_LED_CHANNELS & (1u << i)) bench_hw_led_release(false);
    }
    job.pwm &= ~channels;
}

static uint8_t pattern_begin(uint16_t channels, uint8_t flags, uint32_t rate) {
    if(!channels || (channels & ~BENCH_CHANNEL_MASK)) return BenchJobBadRequest;
    pattern_stop();
    pwm_stop(channels);
    if(!bench_pattern_init(&job.pattern, channels, flags & BENCH_JOB_OPEN_DRAIN, rate)) {
        pattern_stop();
        return BenchJobBadRate;
    }
    for(uint32_t words = PATTERN_WORDS_MAX; words >= PATTERN_WORDS_MIN; words /= 2) {
        job.pattern.words = bench_hw_pattern_alloc(words);
        job.pattern.capacity = words;
        if(job.pattern.words) return BenchJobOk;
    }
    pattern_stop();
    return BenchJobNoMemory;
}

// complete: everything fit
static uint8_t pattern_play(bool complete, uint8_t flags, Writer* out) {
    uint8_t status = BenchJobOk;
    if(!job.pattern.count) {
        status = BenchJobBadRequest;
    } else if(!complete) {
        status = BenchJobNoMemory;
    } else {
        if(job.pattern.channels & BENCH_LED_CHANNELS) {
            bench_hw_led_release(true);
            job.pattern_lent = true;
        }
        if(bench_hw_pattern_start(&job.pattern, flags & BENCH_JOB_LOOP) != BenchHwOk) {
            status = BenchJobBusy;
        }
    }
    if(status == BenchJobOk) {
        put(out, bench_pattern_rate(&job.pattern), 4);
    } else {
        pattern_stop();
    }
    return status;
}

static uint8_t gen_pwm(Reader* in, Writer* out) {
    const uint8_t channel = get(in, 1);
    uint32_t frequency = get(in, 4);
    const uint16_t duty = get(in, 2);
    if(in->bad || in->left || channel >= BENCH_CHANNELS || duty > 1000) return BenchJobBadRequest;
    const uint16_t bit = 1u << channel;
    if(job.pattern.channels & bit) pattern_stop();
    pwm_stop(bit);
    if(bit & BENCH_LED_CHANNELS) bench_hw_led_release(true);
    if(!bench_hw_pwm_start(bench_channel_pin(channel), &frequency, duty)) {
        if(bit & BENCH_LED_CHANNELS) bench_hw_led_release(false);
        return BenchJobBadRate;
    }
    job.pwm |= bit;
    put(out, frequency, 4);
    return BenchJobOk;
}

static uint8_t gen_pattern(Reader* in, Writer* out) {
    const uint16_t channels = get(in, 2);
    const uint8_t flags = get(in, 1);
    const uint32_t rate = get(in, 4);
    if(in->bad) return BenchJobBadRequest;
    const uint8_t status = pattern_begin(channels, flags, rate);
    if(status != BenchJobOk) return status;
    bool complete = true;
    while(in->left && complete) {
        BenchRun run;
        const size_t used = bench_run_decode(in->at, in->left, &run);
        if(!used) {
            pattern_stop();
            return BenchJobBadRequest;
        }
        in->at += used;
        in->left -= used;
        complete = bench_pattern_push(&job.pattern, run.value, run.count);
    }
    return pattern_play(complete, flags, out);
}

static bool pause(uint16_t idle, uint16_t ms, uint32_t rate) {
    const uint32_t samples = (uint64_t)rate * ms / 1000;
    return !samples || bench_pattern_push(&job.pattern, idle, samples);
}

static uint8_t gen_uart(Reader* in, Writer* out) {
    BenchSynthUart uart = {0};
    uart.tx = get(in, 1);
    const uint8_t flags = get(in, 1);
    uart.baud = get(in, 4);
    uart.data_bits = get(in, 1);
    uart.parity = get(in, 1);
    uart.stop_bits = get(in, 1);
    const uint16_t gap = get(in, 2);
    if(in->bad || !in->left || uart.tx >= BENCH_CHANNELS || uart.stop_bits - 1u > 1u ||
       (uart.parity != 'N' && uart.parity != 'E' && uart.parity != 'O')) {
        return BenchJobBadRequest;
    }
    uart.inverted = flags & BENCH_JOB_INVERTED;
    if(uart.baud > BENCH_PATTERN_MAX_RATE_HZ / 8) return BenchJobBadRate;
    // Slow lines get more samples a bit, for the generator's lowest rate.
    const uint32_t rate = uart.baud < 100 ? uart.baud * 64 : uart.baud * 8;
    const uint16_t bit = 1u << uart.tx;
    const uint8_t status = pattern_begin(bit, flags, rate);
    if(status != BenchJobOk) return status;
    const uint16_t idle = uart.inverted ? 0 : bit;
    const bool complete =
        bench_pattern_push(&job.pattern, idle, 16) &&
        bench_synth_uart(&uart, rate, in->at, in->left, bench_pattern_push, &job.pattern) &&
        pause(idle, gap, rate);
    return pattern_play(complete, flags, out);
}

static uint8_t gen_i2c(Reader* in, Writer* out) {
    BenchSynthI2c i2c = {0};
    i2c.scl = get(in, 1);
    i2c.sda = get(in, 1);
    const uint8_t flags = get(in, 1) | BENCH_JOB_OPEN_DRAIN;
    const uint32_t bit_rate = get(in, 4);
    i2c.address = get(in, 1);
    const uint16_t gap = get(in, 2);
    if(in->bad || i2c.scl >= BENCH_CHANNELS || i2c.sda >= BENCH_CHANNELS || i2c.scl == i2c.sda ||
       i2c.address > 0x7F) {
        return BenchJobBadRequest;
    }
    if(bit_rate > BENCH_PATTERN_MAX_RATE_HZ / 4) return BenchJobBadRate;
    const uint16_t lines = (1u << i2c.scl) | (1u << i2c.sda);
    const uint8_t status = pattern_begin(lines, flags, bit_rate * 4);
    if(status != BenchJobOk) return status;
    const bool complete =
        bench_synth_i2c(&i2c, in->at, in->left, bench_pattern_push, &job.pattern) &&
        pause(lines, gap, bit_rate * 4);
    return pattern_play(complete, flags, out);
}

static uint8_t gen_spi(Reader* in, Writer* out) {
    BenchSynthSpi spi = {0};
    spi.sck = get(in, 1);
    spi.mosi = get(in, 1);
    spi.cs = get(in, 1);
    spi.mode = get(in, 1);
    const uint8_t flags = get(in, 1);
    const uint32_t bit_rate = get(in, 4);
    const uint16_t gap = get(in, 2);
    const bool has_cs = spi.cs != 0xFF;
    if(in->bad || !in->left || spi.sck >= BENCH_CHANNELS || spi.mosi >= BENCH_CHANNELS ||
       spi.sck == spi.mosi || spi.mode > 3 ||
       (has_cs && (spi.cs >= BENCH_CHANNELS || spi.cs == spi.sck || spi.cs == spi.mosi))) {
        return BenchJobBadRequest;
    }
    if(bit_rate > BENCH_PATTERN_MAX_RATE_HZ / 4) return BenchJobBadRate;
    const uint16_t cs = has_cs ? 1u << spi.cs : 0;
    const uint16_t lines = (1u << spi.sck) | (1u << spi.mosi) | cs;
    const uint8_t status = pattern_begin(lines, flags, bit_rate * 4);
    if(status != BenchJobOk) return status;
    const uint16_t idle = cs | (spi.mode & 2 ? 1u << spi.sck : 0);
    const bool complete =
        bench_synth_spi(&spi, in->at, in->left, bench_pattern_push, &job.pattern) &&
        pause(idle, gap, bit_rate * 4);
    return pattern_play(complete, flags, out);
}

static uint8_t gen_replay(Reader* in, Writer* out) {
    const uint16_t channels = get(in, 2);
    const uint8_t flags = get(in, 1);
    if(in->bad || in->left) return BenchJobBadRequest;
    BenchStatus capture;
    bench_engine_status(&capture);
    if(!job.logic || capture.state != BenchStateDone) return BenchJobBadState;
    const uint8_t status = pattern_begin(channels, flags, capture.rate);
    if(status != BenchJobOk) return status;
    bench_engine_rewind();
    job.next_part = 0; // a read has to start over as well
    job.pushed_back.count = 0;
    BenchRun run;
    bool complete = true;
    while(complete && bench_engine_read(&run, NULL) == BenchReadRun) {
        complete = bench_pattern_push(&job.pattern, run.value, run.count);
    }
    // A capture that is too long is played as far as it fits.
    return pattern_play(true, flags, out);
}

// ---- the big screen --------------------------------------------------------

static uint8_t screen(Reader* in) {
    const uint8_t on = get(in, 1);
    if(in->bad || in->left || on > 1) return BenchJobBadRequest;
    if(on) bench_job_release(); // it needs the analyzer for itself
    bench_live_show(on);
    return BenchJobOk;
}

static uint8_t screen_key(Reader* in) {
    const uint8_t key = get(in, 1);
    if(in->bad || in->left) return BenchJobBadRequest;
    // Somebody may have closed it with the keyboard.
    if(!bench_live_is_on()) return BenchJobBadState;
    return bench_live_key(key) ? BenchJobOk : BenchJobBadRequest;
}

// --------------------------------------------------------------------------

bool bench_job_holds(void) {
    return job.logic || bench_scope_is_running();
}

void bench_job_release(void) {
    if(job.logic) bench_engine_reset();
    job.logic = false;
    bench_scope_stop();
}

bool bench_job_run(
    const uint8_t* in,
    size_t in_size,
    uint8_t* out,
    size_t out_cap,
    size_t* out_size,
    bool usb) {
    if(!in_size) return false;
    Reader reader = {.at = in + 1, .left = in_size - 1};
    Writer writer = {.data = out, .size = 1};
    uint8_t status = BenchJobBadRequest;
    switch(in[0]) {
    case BenchJobInfo:
        put(&writer, BENCH_JOB_VERSION, 1);
        put(&writer, BENCH_CHANNELS, 1);
        put(&writer, BENCH_ANALOG, 1);
        put(&writer, BENCH_LED_CHANNELS, 2);
        put(&writer, BENCH_MAX_RATE_HZ, 4);
        put(&writer, usb, 1);
        status = BenchJobOk;
        break;
    case BenchJobLogicStart:
        status = logic_start(&reader, &writer, usb);
        break;
    case BenchJobLogicStatus:
        status = logic_status(&writer);
        break;
    case BenchJobLogicStop:
        if(job.logic) bench_engine_stop();
        status = job.logic ? BenchJobOk : BenchJobBadState;
        break;
    case BenchJobLogicRead:
        status = logic_read(&reader, &writer, out_cap);
        break;
    case BenchJobLogicFree:
        if(job.logic) bench_engine_reset();
        job.logic = false;
        status = BenchJobOk;
        break;
    case BenchJobScopeStart:
        status = scope_start(&reader, &writer, usb);
        break;
    case BenchJobScopeRead:
        status = scope_read(&reader, &writer, out_cap);
        break;
    case BenchJobScopeStop:
        bench_scope_stop();
        status = BenchJobOk;
        break;
    case BenchJobGenPwm:
        status = gen_pwm(&reader, &writer);
        break;
    case BenchJobGenPattern:
        status = gen_pattern(&reader, &writer);
        break;
    case BenchJobGenUart:
        status = gen_uart(&reader, &writer);
        break;
    case BenchJobGenI2c:
        status = gen_i2c(&reader, &writer);
        break;
    case BenchJobGenSpi:
        status = gen_spi(&reader, &writer);
        break;
    case BenchJobGenReplay:
        status = gen_replay(&reader, &writer);
        break;
    case BenchJobGenStop:
        pattern_stop();
        pwm_stop(job.pwm);
        status = BenchJobOk;
        break;
    case BenchJobGenStatus:
        put(&writer, bench_hw_pattern_running(), 1);
        put(&writer, job.pattern.channels, 2);
        put(&writer, job.pwm, 2);
        status = BenchJobOk;
        break;
    case BenchJobScreen:
        status = screen(&reader);
        break;
    case BenchJobScreenKey:
        status = screen_key(&reader);
        break;
    default:
        break;
    }
    out[0] = status;
    *out_size = status == BenchJobOk ? writer.size : 1;
    return true;
}
