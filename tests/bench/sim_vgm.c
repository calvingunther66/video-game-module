// A VGM with only the Bench on a pseudo-terminal, for trying PulseView or
// sigrok-cli without hardware:
//   tests/bench/sim.sh             prints the name of the port
//   sigrok-cli -d raspberrypi-pico:conn=<port> --scan
// demo_signal.h says what is on the pins.
#define _GNU_SOURCE
#include "bench_sigrok.h"
#include "demo_signal.h"
#include "fake_hw.h"

#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

int main(void) {
    demo_signal_init();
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
    fake_reset(demo_pins, demo_analog);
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
