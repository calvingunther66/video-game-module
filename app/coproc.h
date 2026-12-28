#pragma once
/*
 * Coprocessor jobs from the Flipper, and events to it.
 *
 * One job runs at a time, on compute_task. uart.c puts a job's chunks
 * together in the RX buffer, submits it, and sends the result from the TX
 * buffer. Events are messages of our own to the Flipper; only those it has
 * subscribed to are sent.
 *
 * To add a task: reserve an id below, write a CoprocHandler and register it
 * with coproc_register_task() before the scheduler starts. The hello tells the
 * Flipper which tasks are registered.
 */
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Task ids. They go over the wire, so they must match CoprocTaskType in
// Flipware's applications/services/coproc/coproc.h.
#define COPROC_TASK_CRC32                 0
#define COPROC_TASK_COMPRESS_HEATSHRINK   1
#define COPROC_TASK_DECOMPRESS_HEATSHRINK 2
#define COPROC_TASK_HID_INJECT            3 // coproc_hid.h
#define COPROC_TASK_GPIO                  4 // coproc_gpio.h; events: pin edges
#define COPROC_TASK_EVENTS                5 // subscribe; events: job progress
#define COPROC_TASK_MOTION                6 // reserved; events: IMU data ready
#define COPROC_TASK_BUS                   7 // coproc_bus.h; events: UART bytes
#define COPROC_TASK_BENCH                 8 // bench/bench_job.h: logic analyzer, scope, generator
#define COPROC_TASK_DESKTOP               9 // drawing for the desktop
#define COPROC_TASK_COUNT                 32

// Must match EXPANSION_WORKER_COPROC_MAX_MESSAGE_SIZE on the Flipper side.
#define COPROC_MAX_MESSAGE_SIZE 4096

// Runs on compute_task. `in` and `out` don't overlap. Return false for a
// malformed job; the Flipper then sees a failed job and falls back to its own
// implementation if it has one. A refusal that the caller should be able to
// tell apart belongs in the result instead.
typedef bool (*CoprocHandler)(
    const uint8_t* in,
    size_t in_size,
    uint8_t* out,
    size_t out_cap,
    size_t* out_size);

void coproc_register_task(uint8_t task_type, CoprocHandler handler);

// Creates the queues and compute_task and registers the built-in tasks.
void coproc_init(void);

// Bit N set: task N is registered.
uint32_t coproc_task_mask(void);

// -- Events ----------------------------------------------------------------

// Whether the Flipper wants this task's events. Cheap: check it before
// collecting what would go into one.
bool coproc_event_wanted(uint8_t task_type);

// Queues a copy of `data` (up to COPROC_MAX_MESSAGE_SIZE bytes) as an event.
// Never blocks. False when nobody wants it, the queue is full or RAM is short:
// the event is lost. Not for interrupt handlers; use a source for those.
bool coproc_event_send(uint8_t task_type, const uint8_t* data, size_t size);

// The other way to send events, for what an interrupt handler collects: a
// function that is asked for bytes whenever the link has room (at least every
// 5 ms while it is quiet). It runs on uart_task: return the number of bytes
// written to `out`, 0 when there is nothing to send, and don't block. With
// `out` NULL it is only asked whether there is something: return 0 or 1.
typedef size_t (*CoprocEventSource)(uint8_t* out, size_t out_cap);
void coproc_register_event_source(uint8_t task_type, CoprocEventSource source);

// Called when the Flipper subscribes to or drops a task's events, on
// compute_task or uart_task.
typedef void (*CoprocEventListener)(uint8_t task_type, bool wanted);
void coproc_register_event_listener(uint8_t task_type, CoprocEventListener listener);

// Tells the Flipper how far the running job is. Call it from a handler.
void coproc_progress(uint8_t percent);

// -- For uart.c ------------------------------------------------------------

uint8_t* coproc_get_rx_buffer(void);

// A job is running or its result hasn't been taken yet: the RX and TX buffers
// are in use, so a new job has to be refused.
bool coproc_busy(void);

// Hands the job in the RX buffer to compute_task. Only when not busy.
void coproc_submit_job(uint16_t job_id, uint8_t task_type, size_t data_size, uint8_t window);

typedef struct {
    uint16_t job_id;
    uint8_t task_type;
    bool is_event;
    bool is_error;
    uint8_t window; // chunks the Flipper takes unconfirmed
    const uint8_t* data;
    size_t size;
} CoprocOutbound;

// The next result or event to send, results first. False: nothing to send.
// Call coproc_outbound_done() once it has been sent or given up.
bool coproc_outbound_next(CoprocOutbound* out);
void coproc_outbound_done(const CoprocOutbound* out, bool refused);

// Whether coproc_outbound_next() may have something.
bool coproc_outbound_ready(void);

// The link went down: forgets a result that nobody waits for any more.
// Subscriptions stay; the Flipper refuses events that it no longer wants.
void coproc_link_reset(void);

// Implemented by uart.c: something was queued, stop waiting on a quiet link.
void uart_link_kick(void);

#ifdef __cplusplus
}
#endif
