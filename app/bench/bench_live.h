#pragma once
/*
 * The big screen: a picture of the pins, taken again several times a second,
 * for as long as somebody watches. Makes its own captures, and only while
 * neither the Flipper nor a computer has the analyzer.
 */
#include "bench_types.h"

// The pins it shows: without those of the LED, which would flicker.
#define BENCH_LIVE_CHANNELS  8
#define BENCH_LIVE_DIVISIONS 10
#define BENCH_LIVE_DIVISION  25 // points
#define BENCH_LIVE_POINTS    (BENCH_LIVE_DIVISIONS * BENCH_LIVE_DIVISION)
#define BENCH_LIVE_TRIGGER   (2 * BENCH_LIVE_DIVISION) // the point it is at

typedef enum {
    BenchLiveKeyUp = 1, // choose a pin
    BenchLiveKeyDown,
    BenchLiveKeyLeft, // shorter time
    BenchLiveKeyRight, // longer time
    BenchLiveKeyTrigger, // on the chosen pin: rising, falling, off
    BenchLiveKeyHold,
} BenchLiveKey;

typedef enum {
    BenchLiveTriggerOff,
    BenchLiveTriggerRising,
    BenchLiveTriggerFalling,
} BenchLiveTrigger;

typedef struct {
    // A point has been high, or low, or both.
    uint8_t high[BENCH_LIVE_POINTS];
    uint8_t low[BENCH_LIVE_POINTS];
    uint32_t frequency[BENCH_LIVE_CHANNELS]; // 0: fewer than two periods
    uint8_t duty[BENCH_LIVE_CHANNELS]; // percent, when there is a frequency
    uint32_t division_us;
    uint32_t count; // pictures so far; 0: none yet
    bool triggered;
    // What was chosen
    BenchLiveTrigger trigger;
    uint8_t selected; // channel, for the trigger too
    bool hold;
    bool busy; // somebody else has the analyzer
} BenchLivePicture;

// Opens the screen or closes it.
void bench_live_show(bool on);
bool bench_live_is_on(void);
// False when it is off, or there is no such key.
bool bench_live_key(uint8_t key);
void bench_live_select(uint8_t channel);

// Call every 20 ms or so while it is on. free: nobody else needs the analyzer.
void bench_live_poll(uint32_t now_ms, bool free);
// Gives the analyzer back at once: somebody is about to use it.
void bench_live_yield(void);
const BenchLivePicture* bench_live_picture(void);

// Puts the picture on the desktop, or takes it away. From bench_screen.c.
void bench_live_screen(bool open);
