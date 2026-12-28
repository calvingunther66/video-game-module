#pragma once
/*
 * VGM Bench inside the firmware: the task that keeps a capture going, the USB
 * port for PulseView and the jobs from the Flipper.
 *
 * There is one analyzer. Whoever starts a capture has it until the capture was
 * read or dropped; the other one is refused.
 */
#include "bench_live.h"

#include <stdbool.h>

// Before the scheduler starts, after coproc_init().
void bench_init(void);

// The Flipper is gone: closes the big screen, which only it can open and which
// nobody could close without a keyboard.
void bench_link_reset(void);

// The ADC is sampling for a capture or the scope.
bool bench_uses_adc(void);

// Runs on the USB task, which TinyUSB must not be called outside of. Returns
// true while there is data to send, so that the task comes back at once.
bool bench_usb_service(void);

// For bench_screen.c, on the desktop's task: bench_live.h with the lock held
void bench_copy_live(BenchLivePicture* picture);
bool bench_press_live(uint8_t key);
void bench_select_live(uint8_t channel);
void bench_close_live(void);
