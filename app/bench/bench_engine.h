#pragma once
/*
 * The capture engine: takes a request, drives the hardware and hands out the
 * samples as runs. One capture at a time; callers serialise their calls.
 *
 * How a capture runs depends on its rate:
 * - Up to BENCH_LIVE_RATE_HZ the CPU keeps up: samples are packed into runs
 *   as they come and the trigger is found on the way. Quiet signals can be
 *   recorded for minutes.
 * - Above that the samples stay raw in memory. The hardware watches for the
 *   trigger and stops by itself, and the runs are made afterwards.
 */
#include "bench_runs.h"
#include "bench_scan.h"

#define BENCH_LIVE_RATE_HZ 4000000u
#define BENCH_MAX_BLOCKS   20

typedef struct {
    uint16_t channels;
    uint8_t analog;
    uint32_t rate; // samples per second
    uint64_t samples; // wanted, history included; 0 = until stopped
    uint64_t pre; // of these, up to this many from before the trigger
    bool fill; // no trigger before there are that many
    BenchTrigger trigger;
    // Keep everything so that it can be read again (Flipper), rather than
    // giving memory back as it is read (PulseView).
    bool retain;
} BenchConfig;

typedef enum {
    BenchErrorNone,
    BenchErrorConfig, // no channels, or an impossible trigger
    BenchErrorRate,
    BenchErrorMemory,
    BenchErrorBusy,
    BenchErrorOverrun, // the reader or the CPU did not keep up
} BenchError;

typedef enum {
    BenchStateIdle,
    BenchStateArmed, // waiting for the trigger
    BenchStateRunning,
    BenchStateDone, // everything is in memory, or was read
    BenchStateFailed,
} BenchState;

typedef struct {
    BenchState state;
    BenchError error;
    bool truncated; // memory ran out before the wanted number of samples
    uint32_t rate; // the real one, rounded to 1 Hz
    uint64_t samples; // kept so far
    uint64_t trigger; // number of the trigger sample within these
} BenchStatus;

BenchError bench_engine_start(const BenchConfig* config);
void bench_engine_stop(void); // ends the capture but keeps what it has
void bench_engine_reset(void); // ends it and frees all memory
// Call about every millisecond while a capture is under way.
void bench_engine_poll(void);
void bench_engine_status(BenchStatus* status);
bool bench_engine_is_active(void);

typedef enum {
    BenchReadWait, // nothing yet
    BenchReadRun,
    BenchReadEnd, // no more to come
} BenchRead;

// The next run. With analog inputs enabled the count is always 1 and analog
// holds one 12-bit value for each of them, in order.
BenchRead bench_engine_read(BenchRun* run, uint16_t* analog);
// Back to the first run; only for captures started with retain.
void bench_engine_rewind(void);

// The rate the hardware can make that is nearest to rate, 0 if none is.
uint32_t bench_engine_real_rate(uint16_t channels, uint8_t analog, uint32_t rate);
// Memory a capture may use at most, in bytes.
uint32_t bench_engine_memory(void);
