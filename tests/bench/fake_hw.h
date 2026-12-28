#pragma once
// A stand-in for the RP2040: samples a made-up signal into the capture ring
// at the pace of a clock that the test moves.
#include "bench_hw.h"

// The GPIO levels (bit n = GPIO n) at a time in seconds.
typedef uint32_t (*FakeSignal)(double seconds);
// A 12-bit reading of analog input n.
typedef uint16_t (*FakeAnalog)(uint8_t input, double seconds);

void fake_reset(FakeSignal signal, FakeAnalog analog);
void fake_advance(double seconds);
double fake_now(void);
void fake_memory(uint8_t blocks); // blocks there are to allocate
uint8_t fake_blocks_in_use(void);
void fake_trigger_latency(uint32_t words); // before the interrupt runs
bool fake_led_released(void);
// What the generator drives now, and the frequency a pin has PWM at (0: none)
bool fake_generating(void);
uint32_t fake_pwm(uint8_t pin, uint16_t* duty);
uint8_t fake_patterns_in_use(void);
// Whether the big screen shows the pins.
bool fake_screen(void);
