#pragma once
/*
 * Speaks the serial protocol of the "raspberrypi-pico" driver in libsigrok,
 * so PulseView and sigrok-cli see the VGM as a logic analyzer and scope.
 *
 * This is an implementation of the protocol, written from its description. It
 * shares no code with sigrok or sigrok-pico, which are GPL.
 *
 * Commands end with a line feed, except the first two:
 *   *            stop and forget everything
 *   +            stop; the data sent so far is closed as usual
 *   i            identify: "SRPICO,A" inputs(2) bytes-per-value "D" channels(2) ",02"
 *   a<n>         scale and offset of an analog input in uV: "806x0"
 *   A<0|1><n>    analog input off or on              answered with "*"
 *   D<0|1><n>    logic channel off or on             "*"
 *   L<n>         number of samples                   "*"
 *   R<n>         sample rate                         "*", or a text on failure
 *   t<m><nn>     trigger on pin nn (channel + 2): 0 low, 1 high, 2 rising,
 *                3 falling, 4 either edge            "*"
 *   p<n>         samples from before the trigger     "*"
 *   F            start, send that number of samples
 *   C            start, send from the trigger on
 *
 * With at most 4 logic channels, none above the fourth and no analog input a
 * byte is one of
 *   0x80 | repeats << 4 | value   the last value again 0-7 times, then value
 *   0x30-0x7F                     the last value again (byte - 47) * 8 times
 * Otherwise every sample is a slice: 7 logic channels a byte (groups with no
 * enabled channel are left out), then 7 bits a byte, low ones first, for each
 * analog input, all with the top bit set. In between, 0x30-0x4F repeats the
 * last slice (byte - 47) times and 0x50-0x7F (byte - 78) * 32 times.
 *
 * "$<n>+" ends the data, n being the number of data bytes before it. "!" says
 * that samples were lost.
 */
#include "bench_engine.h"

typedef struct {
    bool blocked; // somebody else has the hardware: refuse to start

    // Settings, from the commands
    char line[24];
    uint8_t line_length;
    uint16_t channels;
    uint8_t analog;
    uint32_t rate;
    uint32_t samples;
    uint32_t pre;
    BenchTrigger trigger;

    // Answers waiting to be sent
    char reply[96];
    uint8_t reply_length;
    uint8_t reply_sent;

    // The data stream
    bool streaming;
    bool compact; // the 4-channel format
    bool have_last;
    uint8_t last[2 + BENCH_ANALOG * 2]; // slice, or value in the compact format
    uint8_t slice_size;
    uint64_t repeats; // of the last value, not sent yet
    uint32_t bytes; // data bytes sent
} BenchSigrok;

void bench_sigrok_init(BenchSigrok* server);
// The computer closed the port: stop, and give the hardware back.
void bench_sigrok_disconnect(BenchSigrok* server);
void bench_sigrok_receive(BenchSigrok* server, const uint8_t* data, size_t size);
// Fills data with what is to be sent next; 0 when there is nothing now.
size_t bench_sigrok_transmit(BenchSigrok* server, uint8_t* data, size_t size);
bool bench_sigrok_is_streaming(const BenchSigrok* server);
