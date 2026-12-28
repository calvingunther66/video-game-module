#pragma once
/*
 * What the Flipper asks of the Bench: the jobs of COPROC_TASK_BENCH.
 *
 * A job is an op byte and its arguments; the answer is a status byte and,
 * when that is BenchJobOk, what the op returns. Numbers are little-endian.
 * Channels are numbered as in bench_types.h. Must match
 * applications/system/vgm_bench/helpers/bench_link.h in Flipware.
 *
 * op                arguments -> answer
 * Info              -> u8 version, u8 channels, u8 analog inputs, u16 LED channels,
 *                   u32 highest rate, u8 1 if a computer is using the analyzer
 * LogicStart        u16 channels, u32 rate, u32 samples, u32 pre-trigger samples,
 *                   u16 level mask, u16 levels, u16 rising, u16 falling, u16 either edge
 *                   -> u32 real rate
 * LogicStatus       -> u8 BenchState, u8 BenchError, u8 1 if memory ran out,
 *                   u32 real rate, u64 samples, u64 number of the trigger sample
 * LogicStop         ends the capture and keeps what it has
 * LogicRead         u16 part -> u16 part, u8 1 if there is more, runs (bench_runs.h).
 *                   Parts are read in order; part 0 starts over
 * LogicFree         ends the capture and frees its memory
 * ScopeStart        u8 inputs, u32 rate -> u32 real rate
 * ScopeRead         u8 input to trigger on or 0xFF, u8 1 for falling, u16 level,
 *                   u16 points, u16 points before the trigger, u16 stride
 *                   -> u8 bit 0: values follow, bit 1: triggered; u16 values, taking
 *                   turns between the inputs
 * ScopeStop
 * GenPwm            u8 channel, u32 frequency, u16 duty in 1/1000 -> u32 real frequency
 * GenPattern        u16 channels, u8 flags, u32 rate, runs -> u32 real rate
 * GenUart           u8 channel, u8 flags, u32 baud, u8 data bits, u8 'N' 'E' 'O',
 *                   u8 stop bits, u16 pause in ms, bytes -> u32 real rate
 * GenI2c            u8 SCL, u8 SDA, u8 flags, u32 bit rate, u8 address,
 *                   u16 pause in ms, bytes -> u32 real rate
 * GenSpi            u8 SCK, u8 MOSI, u8 CS or 0xFF, u8 mode, u8 flags, u32 bit rate,
 *                   u16 pause in ms, bytes -> u32 real rate
 * GenReplay         u16 channels, u8 flags: the last capture -> u32 real rate
 * GenStop           everything the generator does
 * GenStatus         -> u8 1 while a pattern plays, u16 its channels, u16 channels with PWM
 * Screen            u8 1 to show the pins live on the desktop, 0 to stop that
 * ScreenKey         u8 key (BenchLiveKey), as if pressed there
 *
 * Of the pattern ops the newest one replaces the last. PWM goes on beside it
 * on other channels.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BENCH_JOB_VERSION 1

typedef enum {
    BenchJobInfo = 0x00,
    BenchJobLogicStart = 0x01,
    BenchJobLogicStatus = 0x02,
    BenchJobLogicStop = 0x03,
    BenchJobLogicRead = 0x04,
    BenchJobLogicFree = 0x05,
    BenchJobScopeStart = 0x10,
    BenchJobScopeRead = 0x11,
    BenchJobScopeStop = 0x12,
    BenchJobGenPwm = 0x20,
    BenchJobGenPattern = 0x21,
    BenchJobGenUart = 0x22,
    BenchJobGenI2c = 0x23,
    BenchJobGenSpi = 0x24,
    BenchJobGenReplay = 0x25,
    BenchJobGenStop = 0x26,
    BenchJobGenStatus = 0x27,
    BenchJobScreen = 0x30,
    BenchJobScreenKey = 0x31,
} BenchJobOp;

typedef enum {
    BenchJobOk,
    BenchJobBadRequest, // unknown op, or arguments that can't be
    BenchJobBusy, // a computer has the analyzer, or no hardware is free
    BenchJobBadRate,
    BenchJobNoMemory,
    BenchJobBadState, // nothing to read, or parts out of order
} BenchJobStatus;

// Flags of the pattern ops
#define BENCH_JOB_LOOP       0x01 // over and over
#define BENCH_JOB_OPEN_DRAIN 0x02 // pull low or let go; I2C always does
#define BENCH_JOB_INVERTED   0x04 // UART

// Runs one job; out must have room for at least 32 bytes. usb: a computer is
// using the analyzer. False for an empty job.
bool bench_job_run(
    const uint8_t* in,
    size_t in_size,
    uint8_t* out,
    size_t out_cap,
    size_t* out_size,
    bool usb);

// The Flipper is gone, or somebody else takes over: frees the analyzer and the
// scope. The generator goes on.
void bench_job_release(void);
// Whether there is something to release.
bool bench_job_holds(void);
