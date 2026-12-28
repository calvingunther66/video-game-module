#pragma once
/*
 * VGM Bench inside the firmware: the task that keeps a capture going, the USB
 * port for PulseView and the logic analyzer commands of the console.
 *
 * There is one set of capture hardware. Whoever starts a capture has it until
 * the capture was read or dropped.
 */
#include "bench_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BenchOwnerNone,
    BenchOwnerUsb, // PulseView
    BenchOwnerConsole,
    BenchOwnerFlipper,
} BenchOwner;

// Before the scheduler starts.
void bench_init(void);

// Around every use of the engine. Not recursive.
void bench_lock(void);
bool bench_try_lock(void);
void bench_unlock(void);

// With the lock held: takes the hardware, or false when somebody else has it.
bool bench_take(BenchOwner owner);
void bench_give(BenchOwner owner);
BenchOwner bench_owner(void);

// With the lock held, after a capture was started: polls it from now on.
void bench_kick(void);

// Runs on the USB task, which TinyUSB must not be called outside of. Returns
// true while there is data to send, so that the task comes back at once.
bool bench_usb_service(void);

#ifdef __cplusplus
}
#endif
