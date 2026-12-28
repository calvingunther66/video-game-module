// A VGM with only the Bench on a pseudo-terminal, for trying PulseView or
// sigrok-cli without hardware:
//   tests/bench/sim.sh             prints the name of the port
//   sigrok-cli -d raspberrypi-pico:conn=<port> --scan
// The pins carry a UART (115200 baud, "Flipware Bench") on GPIO 16 (D2), I2C
// (100 kHz, address 0x3C) with SCL on GPIO 17 (D3) and SDA on GPIO 22 (D4),
// a 1 kHz square wave on GPIO 23 (D5); A0 is a 1 kHz sine wave.
#define _GNU_SOURCE
#include "bench_sigrok.h"
#include "bench_synth.h"
#include "fake_hw.h"

#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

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

static uint32_t signal_pins(double t) {
    uint16_t value = uart_line[(size_t)(fmod(t, SECONDS_UART) * STEPS_PER_SECOND)] |
                     i2c_line[(size_t)(fmod(t, SECONDS_I2C) * STEPS_PER_SECOND)];
    if(fmod(t, 0.001) < 0.0005) value |= 8;
    return bench_channels_to_pins(value);
}

static uint16_t signal_analog(uint8_t input, double t) {
    return input ? input * 1000 : 2048 + 1500 * sin(t * 1000 * 2 * M_PI);
}

int main(void) {
    const BenchSynthUart uart = {
        .tx = 0, .baud = 115200, .data_bits = 8, .parity = 'N', .stop_bits = 1, .gap_bits = 100000};
    bench_synth_uart(&uart, STEPS_PER_SECOND, (const uint8_t*)"Flipware Bench", 14, fill_uart, NULL);
    filled = 0;
    const BenchSynthI2c i2c = {.scl = 1, .sda = 2, .address = 0x3C};
    const uint8_t message[] = {0x00, 0xAF, 0x55};
    bench_synth_i2c(&i2c, message, sizeof(message), fill_i2c, NULL);
    while(filled < sizeof(i2c_line) / 2) i2c_line[filled++] = 6;

    const int port = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
    if(port < 0 || grantpt(port) || unlockpt(port)) return 1;
    struct termios raw;
    tcgetattr(port, &raw);
    cfmakeraw(&raw);
    tcsetattr(port, TCSANOW, &raw);
    // Keep the other end open, so that the port outlives each user of it.
    const int keep = open(ptsname(port), O_RDWR | O_NOCTTY);
    (void)keep;
    printf("%s\n", ptsname(port));
    fflush(stdout);

    static BenchSigrok server;
    bench_sigrok_init(&server);
    fake_reset(signal_pins, signal_analog);
    struct timespec last;
    clock_gettime(CLOCK_MONOTONIC, &last);
    uint8_t out[512];
    size_t out_size = 0, out_sent = 0;
    while(true) {
        struct pollfd wait = {.fd = port, .events = POLLIN};
        poll(&wait, 1, 1);
        uint8_t in[64];
        const ssize_t got = read(port, in, sizeof(in));
        if(got > 0) bench_sigrok_receive(&server, in, got);

        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        double passed = now.tv_sec - last.tv_sec + (now.tv_nsec - last.tv_nsec) * 1e-9;
        last = now;
        if(passed > 0.002) passed = 0.002; // a busy computer slows the world
        fake_advance(passed);
        bench_engine_poll();
        for(int i = 0; i < 16; i++) {
            if(out_sent == out_size) {
                out_sent = 0;
                out_size = bench_sigrok_transmit(&server, out, sizeof(out));
                if(!out_size) break;
            }
            const ssize_t put = write(port, out + out_sent, out_size - out_sent);
            if(put <= 0) break;
            out_sent += put;
        }
    }
}
