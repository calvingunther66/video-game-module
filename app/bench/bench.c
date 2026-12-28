#include "bench.h"
#include "bench_hw.h"
#include "bench_job.h"
#include "bench_live.h"
#include "bench_sigrok.h"
#include "../coproc.h"
#include "../led.h"

#include <stdlib.h>
#include <string.h>
#include <FreeRTOS.h>
#include <semphr.h>
#include <task.h>
#include <tusb.h>

#define BENCH_TASK_STACK_WORDS 512
// Above every other task: a fast capture fills its ring in a few ms.
#define BENCH_TASK_PRIORITY 2

// What the rest of the firmware may need at any time, in one piece: screen
// frames, RPC messages and events all come from the heap.
#define HEAP_RESERVE (24u * 1024u)

#define USB_PORT    2 // the CDC port, see usb_descriptors.c
#define USB_STRETCH 512

static SemaphoreHandle_t mutex;
static TaskHandle_t bench_task_handle;

static void bench_lock(void) {
    xSemaphoreTake(mutex, portMAX_DELAY);
}

static bool bench_try_lock(void) {
    return xSemaphoreTake(mutex, 0) == pdTRUE;
}

static void bench_unlock(void) {
    xSemaphoreGive(mutex);
}

// The big screen looks this often whether it may take the next picture.
#define LIVE_POLL_MS 20

// Has the bench task poll the engine from now on.
static void bench_kick(void) {
    xTaskNotifyGive(bench_task_handle);
}

static bool usb_has_it; // a program on the computer has the port open
static bool flipper_has_it(void);

static void bench_task(void* unused) {
    (void)unused;
    for(;;) {
        bench_lock();
        bench_engine_poll();
        const bool live = bench_live_is_on();
        if(live) {
            bench_live_poll(
                xTaskGetTickCount() * portTICK_PERIOD_MS, !usb_has_it && !flipper_has_it());
        }
        const bool active = bench_engine_is_active();
        bench_unlock();
        if(active) {
            vTaskDelay(pdMS_TO_TICKS(1));
        } else if(live) {
            vTaskDelay(pdMS_TO_TICKS(LIVE_POLL_MS));
        } else {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        }
    }
}

bool bench_uses_adc(void) {
    return bench_hw_adc_active();
}

// Memory --------------------------------------------------------------------

static void* alloc_with_reserve(size_t size) {
    // Nobody else gets to see the heap without the reserve.
    vTaskSuspendAll();
    void* block = malloc(size);
    void* reserve = block ? malloc(HEAP_RESERVE) : NULL;
    if(!reserve) {
        free(block);
        block = NULL;
    }
    free(reserve);
    xTaskResumeAll();
    return block;
}

uint32_t* bench_hw_block_alloc(void) {
    return alloc_with_reserve(BENCH_BLOCK_SIZE);
}

void bench_hw_block_free(uint32_t* block) {
    free(block);
}

uint32_t* bench_hw_pattern_alloc(uint32_t words) {
    return alloc_with_reserve(words * sizeof(uint32_t));
}

void bench_hw_pattern_free(uint32_t* words) {
    free(words);
}

void bench_hw_led_release(bool released) {
    static uint8_t users;
    users += released ? 1 : -1;
    led_lend(users != 0);
}

// PulseView -----------------------------------------------------------------

static BenchSigrok server;

// The Flipper app asks several times a second. If it stopped, it is gone, and
// a computer may have the analyzer.
#define FLIPPER_GONE_MS 5000
static TickType_t flipper_last_seen;

static bool flipper_has_it(void) {
    if(!bench_job_holds()) return false;
    if(xTaskGetTickCount() - flipper_last_seen < pdMS_TO_TICKS(FLIPPER_GONE_MS)) return true;
    bench_job_release();
    return false;
}

bool bench_usb_service(void) {
    static bool connected, streaming;
    static uint8_t out[USB_STRETCH];
    static size_t out_size, out_sent;

    const bool open = tud_cdc_n_connected(USB_PORT);
    if(!open && !connected) return false;
    if(!bench_try_lock()) return true;

    if(open != connected) {
        connected = usb_has_it = open;
        if(open) bench_live_yield();
        out_size = out_sent = 0;
        bench_sigrok_disconnect(&server);
        if(!open) tud_cdc_n_read_flush(USB_PORT);
    }
    if(!open) {
        bench_unlock();
        return false;
    }

    while(tud_cdc_n_available(USB_PORT)) {
        server.blocked = flipper_has_it();
        uint8_t in[64];
        const uint32_t size = tud_cdc_n_read(USB_PORT, in, sizeof(in));
        if(memchr(in, '*', size)) out_size = out_sent = 0; // start afresh
        bench_sigrok_receive(&server, in, size);
    }

    for(uint8_t i = 0; i < 4; i++) {
        if(out_sent == out_size) {
            out_sent = 0;
            out_size = bench_sigrok_transmit(&server, out, sizeof(out));
            if(!out_size) break;
        }
        const uint32_t room = tud_cdc_n_write_available(USB_PORT);
        if(!room) break;
        const uint32_t left = out_size - out_sent;
        out_sent += tud_cdc_n_write(USB_PORT, &out[out_sent], left < room ? left : room);
    }
    tud_cdc_n_write_flush(USB_PORT);

    if(bench_sigrok_is_streaming(&server) && !streaming) bench_kick();
    streaming = bench_sigrok_is_streaming(&server);
    bench_unlock();
    return out_sent < out_size;
}

// The Flipper ---------------------------------------------------------------

static bool bench_coproc_run(
    const uint8_t* in,
    size_t in_size,
    uint8_t* out,
    size_t out_cap,
    size_t* out_size) {
    bench_lock();
    flipper_last_seen = xTaskGetTickCount();
    const bool ok =
        bench_job_run(in, in_size, out, out_cap, out_size, bench_sigrok_is_streaming(&server));
    if(bench_engine_is_active() || bench_live_is_on()) bench_kick();
    bench_unlock();
    return ok;
}

// The big screen --------------------------------------------------------------

void bench_copy_live(BenchLivePicture* picture) {
    bench_lock();
    *picture = *bench_live_picture();
    bench_unlock();
}

bool bench_press_live(uint8_t key) {
    bench_lock();
    const bool used = bench_live_key(key);
    bench_unlock();
    return used;
}

void bench_select_live(uint8_t channel) {
    bench_lock();
    bench_live_select(channel);
    bench_unlock();
}

void bench_close_live(void) {
    bench_lock();
    bench_live_show(false);
    bench_unlock();
}

void bench_link_reset(void) {
    bench_close_live();
}

void bench_init(void) {
    mutex = xSemaphoreCreateMutex();
    configASSERT(mutex);
    bench_sigrok_init(&server);
    coproc_register_task(COPROC_TASK_BENCH, bench_coproc_run);
    const BaseType_t status = xTaskCreate(
        bench_task, "bench", BENCH_TASK_STACK_WORDS, NULL, BENCH_TASK_PRIORITY, &bench_task_handle);
    configASSERT(status == pdPASS);
    (void)status;
}
