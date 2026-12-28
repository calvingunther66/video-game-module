// See demo_signal.h.
#include "demo_signal.h"
#include "bench_synth.h"

#include <math.h>
#include <stdio.h>

#define SECONDS_UART 0.004
#define SECONDS_I2C  0.003
#define STEPS_PER_SECOND 4000000

static uint16_t uart_line[16000];
static uint16_t i2c_line[12000];
static size_t filled;

static bool fill_uart(void* context, uint16_t value, uint32_t count) {
    (void)context;
    while(count-- && filled < sizeof(uart_line) / 2) uart_line[filled++] = value;
    return true;
}
static bool fill_i2c(void* context, uint16_t value, uint32_t count) {
    (void)context;
    for(count *= 10; count && filled < sizeof(i2c_line) / 2; count--) i2c_line[filled++] = value;
    return true;
}

uint32_t demo_pins(double t) {
    uint16_t value = uart_line[(size_t)(fmod(t, SECONDS_UART) * STEPS_PER_SECOND)] |
                     i2c_line[(size_t)(fmod(t, SECONDS_I2C) * STEPS_PER_SECOND)];
    if(fmod(t, 0.001) < 0.0005) value |= 8;
    return bench_channels_to_pins(value);
}

uint16_t demo_analog(uint8_t input, double t) {
    return input ? input * 1000 : 2048 + 1500 * sin(t * 1000 * 2 * M_PI);
}

void demo_signal_init(void) {
    filled = 0;
    const BenchSynthUart uart = {
        .tx = 0, .baud = 115200, .data_bits = 8, .parity = 'N', .stop_bits = 1, .gap_bits = 100000};
    bench_synth_uart(&uart, STEPS_PER_SECOND, (const uint8_t*)"Flipware Bench", 14, fill_uart, NULL);
    filled = 0;
    const BenchSynthI2c i2c = {.scl = 1, .sda = 2, .address = 0x3C};
    const uint8_t message[] = {0x00, 0xAF, 0x55};
    bench_synth_i2c(&i2c, message, sizeof(message), fill_i2c, NULL);
    while(filled < sizeof(i2c_line) / 2) i2c_line[filled++] = 6;
}
