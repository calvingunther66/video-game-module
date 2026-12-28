#pragma once
/*
 * What the capture engine needs from the hardware. bench_hw_rp2040.c does it
 * with PIO, DMA and the ADC; tests/bench has a stand-in fed from a signal.
 *
 * Both converters write into a ring of memory blocks. A position is the
 * number of words (logic) or conversions (ADC) written since the start, so
 * position modulo the ring size is the place in the ring.
 */
#include "bench_types.h"

typedef enum {
    BenchHwOk,
    BenchHwBusy, // no free state machine, DMA channel or converter
} BenchHwError;

typedef struct {
    uint32_t pins; // GPIO mask of the captured channels
    uint8_t base_pin; // first pin of the window that is sampled
    uint8_t bits; // per sample
    uint32_t divider; // clk_sys cycles per PIO cycle, times 256
    uint8_t cycles; // PIO cycles per sample: 1 or 32
    uint32_t* const* blocks; // BENCH_BLOCK_WORDS each
    uint8_t block_count;
    uint32_t words; // stop after this many, 0 = keep going round the ring

    // Watch the pins in hardware, for rates too high to search as they come.
    bool trigger;
    uint32_t trigger_pins; // GPIO mask that must match...
    uint32_t trigger_levels; // ...these levels
    // -1, or a pin that must have changed: to its level when it is one of
    // trigger_pins, from what it was at the start when it is not.
    int8_t trigger_edge_pin;
    uint32_t trigger_post_words; // at least this many after the trigger
} BenchHwLogic;

BenchHwError bench_hw_logic_start(const BenchHwLogic* plan);
void bench_hw_logic_stop(void); // also frees everything the start took
uint64_t bench_hw_logic_position(void);
bool bench_hw_logic_running(void); // false once a finite capture is complete
bool bench_hw_logic_lost(void); // samples were lost before reaching memory
// True once the hardware trigger fired, with the position at that moment.
bool bench_hw_logic_triggered(uint64_t* position);

typedef struct {
    uint8_t inputs; // mask of GPIO 26-29
    uint32_t divider; // ADC clock cycles per conversion, times 256
    uint32_t* const* blocks; // two conversions a word, first in the low half
    uint8_t block_count; // a power of two, 16 at most
} BenchHwAdc;

BenchHwError bench_hw_adc_start(const BenchHwAdc* plan);
void bench_hw_adc_stop(void);
uint64_t bench_hw_adc_position(void);
bool bench_hw_adc_lost(void);

// One block of BENCH_BLOCK_SIZE bytes, or NULL when the rest of the firmware
// needs what is left.
uint32_t* bench_hw_block_alloc(void);
void bench_hw_block_free(uint32_t* block);

// GPIO 21, 24 and 25 drive the RGB LED unless a capture looks at them.
void bench_hw_led_release(bool released);
