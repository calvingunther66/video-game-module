#pragma once
/*
 * Something to look at. The pins carry a UART (115200 baud, "Flipware Bench")
 * on GPIO 16 (D2), I2C (100 kHz, address 0x3C) with SCL on GPIO 17 (D3) and
 * SDA on GPIO 22 (D4), and a 1 kHz square wave on GPIO 23 (D5). A0 is a 1 kHz
 * sine wave.
 */
#include "bench_window.h"

void demo_signal_init(void);
uint32_t demo_pins(double seconds);
uint16_t demo_analog(uint8_t input, double seconds);
