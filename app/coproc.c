#include "coproc.h"
#include "coproc_bus.h"
#include "coproc_gpio.h"
#include "coproc_heatshrink.h"
#include "coproc_hid.h"

#include <string.h>
#include <stdlib.h>
#include <FreeRTOS.h>
#include <task.h>
#include <queue.h>

// Events that wait for the link. A slow or busy link drops new ones rather
// than let them use up the heap.
#define EVENT_QUEUE_LEN 8
// The most a source may put into one event.
#define EVENT_SOURCE_MAX 504

// In words. The handlers keep big buffers off the stack: heatshrink's state
// (about 1.5 KB) comes from the heap for the length of a job.
#define COMPUTE_TASK_STACK_WORDS 768

typedef struct {
    uint16_t job_id;
    uint8_t task_type;
    uint8_t window;
    size_t data_size;
} CoprocJob;

typedef struct {
    uint8_t task_type;
    size_t size;
    uint8_t data[];
} CoprocEvent;

static uint8_t rx_buffer[COPROC_MAX_MESSAGE_SIZE];
static uint8_t tx_buffer[COPROC_MAX_MESSAGE_SIZE];
static uint8_t source_buffer[EVENT_SOURCE_MAX];

static CoprocHandler handlers[COPROC_TASK_COUNT];
static CoprocEventSource sources[COPROC_TASK_COUNT];
static CoprocEventListener listeners[COPROC_TASK_COUNT];

static QueueHandle_t job_queue; // CoprocJob, length 1
static QueueHandle_t event_queue; // CoprocEvent*

// `busy` is set by uart_task before a job is queued and cleared by it once the
// result has gone out, so the two buffers never have two owners.
static volatile bool busy;
static volatile bool result_ready; // set last by compute_task, with `result`
static volatile bool result_unwanted; // the link went down while the job ran
static CoprocOutbound result;

static volatile uint16_t running_job; // for coproc_progress(), 0: none
static volatile uint32_t event_mask;
static uint8_t peer_window = 1;
static uint16_t event_id;
static uint8_t source_turn;

void coproc_register_task(uint8_t task_type, CoprocHandler handler) {
    configASSERT(task_type < COPROC_TASK_COUNT);
    handlers[task_type] = handler;
}

void coproc_register_event_source(uint8_t task_type, CoprocEventSource source) {
    configASSERT(task_type < COPROC_TASK_COUNT);
    sources[task_type] = source;
}

void coproc_register_event_listener(uint8_t task_type, CoprocEventListener listener) {
    configASSERT(task_type < COPROC_TASK_COUNT);
    listeners[task_type] = listener;
}

uint32_t coproc_task_mask(void) {
    uint32_t mask = 0;
    for(uint8_t i = 0; i < COPROC_TASK_COUNT; i++) {
        if(handlers[i]) mask |= 1ul << i;
    }
    return mask;
}

// Events --------------------------------------------------------------------

static void event_mask_set(uint32_t mask) {
    taskENTER_CRITICAL();
    const uint32_t changed = event_mask ^ mask;
    event_mask = mask;
    taskEXIT_CRITICAL();

    for(uint8_t i = 0; i < COPROC_TASK_COUNT; i++) {
        if((changed & (1ul << i)) && listeners[i]) listeners[i](i, (mask & (1ul << i)) != 0);
    }
}

bool coproc_event_wanted(uint8_t task_type) {
    return task_type < COPROC_TASK_COUNT && (event_mask & (1ul << task_type)) != 0;
}

bool coproc_event_send(uint8_t task_type, const uint8_t* data, size_t size) {
    if(!coproc_event_wanted(task_type) || size > COPROC_MAX_MESSAGE_SIZE) return false;

    CoprocEvent* event = malloc(sizeof(CoprocEvent) + size);
    if(!event) return false;
    event->task_type = task_type;
    event->size = size;
    if(size) memcpy(event->data, data, size);

    if(xQueueSend(event_queue, &event, 0) != pdTRUE) {
        free(event);
        return false;
    }
    uart_link_kick();
    return true;
}

void coproc_progress(uint8_t percent) {
    const uint16_t job_id = running_job;
    if(!job_id) return;
    const uint8_t data[3] = {(uint8_t)job_id, (uint8_t)(job_id >> 8), percent};
    coproc_event_send(COPROC_TASK_EVENTS, data, sizeof(data));
}

// Payload: u32 LE mask of the tasks whose events are wanted. Result: the mask
// as accepted, i.e. without tasks that this firmware doesn't have.
static bool events_run(
    const uint8_t* in,
    size_t in_size,
    uint8_t* out,
    size_t out_cap,
    size_t* out_size) {
    if(in_size != 4 || out_cap < 4) return false;
    uint32_t mask = 0;
    for(int i = 0; i < 4; i++) mask |= (uint32_t)in[i] << (8 * i);
    mask &= coproc_task_mask();
    event_mask_set(mask);
    for(int i = 0; i < 4; i++) out[i] = (uint8_t)(mask >> (8 * i));
    *out_size = 4;
    return true;
}

// Built-in compute tasks ----------------------------------------------------

// Same reflected nibble-table CRC-32/ISO-HDLC as Flipware's
// lib/toolbox/crc32_calc.c, so results match its local fallback bit for bit.
static bool crc32_run(
    const uint8_t* in,
    size_t in_size,
    uint8_t* out,
    size_t out_cap,
    size_t* out_size) {
    static const uint32_t rtable[16] = {
        0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4,
        0x4db26158, 0x5005713c, 0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
        0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c,
    };
    if(out_cap < sizeof(uint32_t)) return false;

    uint32_t crc = ~0u;
    for(size_t i = 0; i < in_size; i++) {
        crc = (crc >> 4) ^ rtable[(crc ^ (in[i] >> 0)) & 0xf];
        crc = (crc >> 4) ^ rtable[(crc ^ (in[i] >> 4)) & 0xf];
    }
    crc = ~crc;
    memcpy(out, &crc, sizeof(crc));
    *out_size = sizeof(crc);
    return true;
}

// Jobs ----------------------------------------------------------------------

static void compute_task(void* unused_arg) {
    (void)unused_arg;

    for(;;) {
        CoprocJob job;
        if(xQueueReceive(job_queue, &job, portMAX_DELAY) != pdTRUE) continue;

        const CoprocHandler handler =
            job.task_type < COPROC_TASK_COUNT ? handlers[job.task_type] : NULL;
        size_t size = 0;
        running_job = job.job_id;
        const bool ok =
            handler && handler(rx_buffer, job.data_size, tx_buffer, sizeof(tx_buffer), &size);
        running_job = 0;

        result = (CoprocOutbound){
            .job_id = job.job_id,
            .task_type = job.task_type,
            .is_error = !ok,
            .window = job.window,
            .data = tx_buffer,
            .size = ok ? size : 0,
        };
        // uart_task is on this core too, so a compiler barrier is enough.
        __asm volatile("" ::: "memory");
        result_ready = true;
        uart_link_kick();
    }
}

uint8_t* coproc_get_rx_buffer(void) {
    return rx_buffer;
}

bool coproc_busy(void) {
    return busy;
}

void coproc_submit_job(uint16_t job_id, uint8_t task_type, size_t data_size, uint8_t window) {
    const CoprocJob job = {
        .job_id = job_id,
        .task_type = task_type,
        .window = window,
        .data_size = data_size,
    };
    peer_window = window;
    result_unwanted = false;
    busy = true;
    xQueueSend(job_queue, &job, 0); // has room: not busy means it is empty
}

// Outbound ------------------------------------------------------------------

bool coproc_outbound_ready(void) {
    if(result_ready) return true;
    if(!event_queue || !event_mask) return false;
    if(uxQueueMessagesWaiting(event_queue)) return true;
    for(uint8_t i = 0; i < COPROC_TASK_COUNT; i++) {
        if(sources[i] && coproc_event_wanted(i) && sources[i](NULL, 0)) return true;
    }
    return false;
}

static bool event_outbound(CoprocOutbound* out, uint8_t task_type, const uint8_t* data, size_t size) {
    if(++event_id == 0) event_id = 1;
    *out = (CoprocOutbound){
        .job_id = event_id,
        .task_type = task_type,
        .is_event = true,
        .window = peer_window,
        .data = data,
        .size = size,
    };
    return true;
}

bool coproc_outbound_next(CoprocOutbound* out) {
    if(result_ready) {
        if(!result_unwanted) {
            *out = result;
            return true;
        }
        result_ready = false;
        result_unwanted = false;
        busy = false;
    }

    CoprocEvent* event;
    while(xQueueReceive(event_queue, &event, 0) == pdTRUE) {
        if(coproc_event_wanted(event->task_type)) {
            return event_outbound(out, event->task_type, event->data, event->size);
        }
        free(event);
    }

    // The sources take turns, so a busy one can't keep the others waiting.
    for(uint8_t n = 0; n < COPROC_TASK_COUNT; n++) {
        source_turn = (source_turn + 1) % COPROC_TASK_COUNT;
        if(!sources[source_turn] || !coproc_event_wanted(source_turn)) continue;
        const size_t size = sources[source_turn](source_buffer, sizeof(source_buffer));
        if(size) return event_outbound(out, source_turn, source_buffer, size);
    }
    return false;
}

void coproc_outbound_done(const CoprocOutbound* out, bool refused) {
    if(!out->is_event) {
        result_ready = false;
        busy = false;
        return;
    }
    if(out->data != source_buffer) free((void*)(out->data - offsetof(CoprocEvent, data)));
    // The Flipper refuses an event that nobody there wants (any more).
    if(refused) event_mask_set(event_mask & ~(1ul << out->task_type));
}

void coproc_link_reset(void) {
    if(busy) result_unwanted = true;
}

void coproc_init(void) {
    job_queue = xQueueCreate(1, sizeof(CoprocJob));
    event_queue = xQueueCreate(EVENT_QUEUE_LEN, sizeof(CoprocEvent*));

    coproc_register_task(COPROC_TASK_CRC32, crc32_run);
    // Byte-compatible with Flipware's compress_encode/decode. A result that
    // doesn't fit the TX buffer fails the job.
    coproc_register_task(COPROC_TASK_COMPRESS_HEATSHRINK, coproc_heatshrink_encode);
    coproc_register_task(COPROC_TASK_DECOMPRESS_HEATSHRINK, coproc_heatshrink_decode);
    coproc_register_task(COPROC_TASK_HID_INJECT, coproc_hid_run);
    coproc_register_task(COPROC_TASK_EVENTS, events_run);
    coproc_gpio_init();
    coproc_bus_init();

    TaskHandle_t handle = NULL;
    BaseType_t status = xTaskCreate(
        compute_task, "compute_task", COMPUTE_TASK_STACK_WORDS, NULL, tskIDLE_PRIORITY + 1, &handle);
    configASSERT(status == pdPASS);
    (void)status;
}
