#include "bench_live.h"
#include "bench_engine.h"

#include <string.h>

// A picture is taken this often at most.
#define PERIOD_MS 80
// Without a trigger for this long it shows what there is.
#define PATIENCE_MS 400
#define SAMPLES_PER_DIVISION 100

static const uint32_t divisions_us[] = {
    1,   2,    5,    10,   20,    50,    100,   200,
    500, 1000, 2000, 5000, 10000, 20000, 50000, 100000,
};
#define DIVISION_COUNT (sizeof(divisions_us) / sizeof(divisions_us[0]))

static struct {
    bool on;
    bool capturing; // the engine works for us
    bool impatient; // this time without the trigger
    uint8_t division;
    uint32_t started; // ms
    bool ran; // `started` means something
    BenchLivePicture picture;
} live = {.division = 6};

static BenchLivePicture* const picture = &live.picture;

void bench_live_show(bool on) {
    if(on == live.on) return;
    bench_live_yield();
    live.on = on;
    live.ran = false;
    if(on) {
        const BenchLivePicture before = *picture;
        memset(picture, 0, sizeof(*picture));
        picture->trigger = before.trigger;
        picture->selected = before.selected;
        picture->division_us = divisions_us[live.division];
    }
    bench_live_screen(on);
}

bool bench_live_is_on(void) {
    return live.on;
}

const BenchLivePicture* bench_live_picture(void) {
    return picture;
}

void bench_live_yield(void) {
    if(live.capturing) bench_engine_reset();
    live.capturing = false;
}

// The next picture is taken at once, with what was chosen now.
static void again(void) {
    bench_live_yield();
    live.ran = false;
    live.impatient = false;
    picture->hold = false;
}

void bench_live_select(uint8_t channel) {
    if(!live.on || channel >= BENCH_LIVE_CHANNELS || channel == picture->selected) return;
    picture->selected = channel;
    if(picture->trigger != BenchLiveTriggerOff) again();
}

bool bench_live_key(uint8_t key) {
    if(!live.on) return false;
    switch(key) {
    case BenchLiveKeyUp:
        if(picture->selected) bench_live_select(picture->selected - 1);
        return true;
    case BenchLiveKeyDown:
        bench_live_select(picture->selected + 1);
        return true;
    case BenchLiveKeyLeft:
        if(live.division) {
            live.division--;
            again();
        }
        return true;
    case BenchLiveKeyRight:
        if(live.division + 1u < DIVISION_COUNT) {
            live.division++;
            again();
        }
        return true;
    case BenchLiveKeyTrigger:
        picture->trigger = (picture->trigger + 1) % 3;
        again();
        return true;
    case BenchLiveKeyHold:
        picture->hold = !picture->hold;
        if(picture->hold) bench_live_yield();
        return true;
    default:
        return false;
    }
}

static void start(void) {
    const uint32_t division_us = divisions_us[live.division];
    const uint16_t channels = (1u << BENCH_LIVE_CHANNELS) - 1;
    const uint16_t bit = 1u << picture->selected;
    BenchConfig config = {
        .channels = channels,
        .rate = SAMPLES_PER_DIVISION * 1000000u / division_us,
        .retain = true,
    };
    if(config.rate > BENCH_MAX_RATE_WIDE_HZ) config.rate = BENCH_MAX_RATE_WIDE_HZ;
    const uint32_t rate = bench_engine_real_rate(channels, 0, config.rate);
    // The rate that comes out decides how many samples a division has.
    config.samples = (uint64_t)rate * division_us * BENCH_LIVE_DIVISIONS / 1000000u + 1;
    if(picture->trigger != BenchLiveTriggerOff && !live.impatient) {
        config.fill = true;
        // Rounded up, or the first point would stay empty.
        config.pre = (config.samples * BENCH_LIVE_TRIGGER + BENCH_LIVE_POINTS - 1) / BENCH_LIVE_POINTS;
        if(picture->trigger == BenchLiveTriggerRising) {
            config.trigger.rising = bit;
        } else {
            config.trigger.falling = bit;
        }
    }
    live.capturing = bench_engine_start(&config) == BenchErrorNone;
}

// Makes the picture of what the engine has.
static void draw(const BenchStatus* status) {
    static struct {
        uint32_t rises, first, last, high, high_at_last;
    } seen[BENCH_LIVE_CHANNELS];
    memset(seen, 0, sizeof(seen));
    memset(picture->high, 0, sizeof(picture->high));
    memset(picture->low, 0, sizeof(picture->low));
    picture->division_us = divisions_us[live.division];
    const uint64_t scale = (uint64_t)status->rate * picture->division_us;

    // The trigger goes to its place, also when the history fell short.
    const bool waited = picture->trigger != BenchLiveTriggerOff && !live.impatient;
    const int64_t shift =
        waited ? (int64_t)BENCH_LIVE_TRIGGER -
                     (int64_t)(status->trigger * BENCH_LIVE_DIVISION * 1000000u / scale) :
                 0;

    BenchRun run;
    uint32_t at = 0;
    uint8_t before = 0;
    bench_engine_rewind();
    while(bench_engine_read(&run, NULL) == BenchReadRun) {
        const uint8_t value = run.value;
        const uint32_t last = at + run.count - 1;
        const int64_t from = (int64_t)((uint64_t)at * BENCH_LIVE_DIVISION * 1000000u / scale) + shift;
        const int64_t to =
            (int64_t)((uint64_t)last * BENCH_LIVE_DIVISION * 1000000u / scale) + shift;
        for(int64_t x = from < 0 ? 0 : from; x <= to && x < BENCH_LIVE_POINTS; x++) {
            picture->high[x] |= value;
            picture->low[x] |= (uint8_t)~value;
        }
        const uint8_t rising = at ? value & ~before : 0;
        for(uint8_t i = 0; i < BENCH_LIVE_CHANNELS; i++) {
            const uint8_t bit = 1u << i;
            if(rising & bit) {
                if(!seen[i].rises++) {
                    seen[i].first = at;
                    seen[i].high = 0;
                }
                seen[i].last = at;
                seen[i].high_at_last = seen[i].high;
            }
            if(value & bit) seen[i].high += run.count;
        }
        before = value;
        at += run.count;
    }
    for(uint8_t i = 0; i < BENCH_LIVE_CHANNELS; i++) {
        picture->frequency[i] = 0;
        if(seen[i].rises < 2) continue;
        const uint32_t span = seen[i].last - seen[i].first;
        picture->frequency[i] =
            ((uint64_t)status->rate * (seen[i].rises - 1) + span / 2) / span;
        picture->duty[i] = ((uint64_t)seen[i].high_at_last * 100 + span / 2) / span;
    }
    picture->triggered = waited;
    picture->count++;
}

void bench_live_poll(uint32_t now_ms, bool free) {
    if(!live.on) return;
    picture->busy = !free;
    if(!free) {
        bench_live_yield();
        live.ran = false;
        return;
    }
    if(live.capturing) {
        BenchStatus status;
        bench_engine_status(&status);
        if(status.state == BenchStateDone) {
            draw(&status);
            bench_live_yield();
            live.impatient = false;
        } else if(status.state == BenchStateArmed) {
            if(now_ms - live.started > PATIENCE_MS) {
                bench_live_yield();
                live.impatient = true;
                live.ran = false;
            }
        } else if(status.state != BenchStateRunning) {
            bench_live_yield(); // the signals were too busy: once more
        }
        return;
    }
    if(picture->hold || (live.ran && now_ms - live.started < PERIOD_MS)) return;
    live.started = now_ms;
    live.ran = true;
    start();
}
