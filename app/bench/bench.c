#include "bench.h"
#include "bench_hw.h"
#include "bench_sigrok.h"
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
static BenchOwner current_owner;

void bench_lock(void) {
    xSemaphoreTake(mutex, portMAX_DELAY);
}

bool bench_try_lock(void) {
    return xSemaphoreTake(mutex, 0) == pdTRUE;
}

void bench_unlock(void) {
    xSemaphoreGive(mutex);
}

bool bench_take(BenchOwner owner) {
    if(current_owner != BenchOwnerNone && current_owner != owner) return false;
    current_owner = owner;
    return true;
}

void bench_give(BenchOwner owner) {
    if(current_owner == owner) current_owner = BenchOwnerNone;
}

BenchOwner bench_owner(void) {
    return current_owner;
}

void bench_kick(void) {
    xTaskNotifyGive(bench_task_handle);
}

static void bench_task(void* unused) {
    (void)unused;
    for(;;) {
        bench_lock();
        bench_engine_poll();
        const bool active = bench_engine_is_active();
        bench_unlock();
        if(active) {
            vTaskDelay(pdMS_TO_TICKS(1));
        } else {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        }
    }
}

// Memory --------------------------------------------------------------------

uint32_t* bench_hw_block_alloc(void) {
    // Nobody else gets to see the heap without the reserve.
    vTaskSuspendAll();
    uint32_t* block = malloc(BENCH_BLOCK_SIZE);
    void* reserve = block ? malloc(HEAP_RESERVE) : NULL;
    if(!reserve) {
        free(block);
        block = NULL;
    }
    free(reserve);
    xTaskResumeAll();
    return block;
}

void bench_hw_block_free(uint32_t* block) {
    free(block);
}

void bench_hw_led_release(bool released) {
    led_lend(released);
}

// PulseView -----------------------------------------------------------------

static BenchSigrok server;

bool bench_usb_service(void) {
    static bool connected;
    static uint8_t out[USB_STRETCH];
    static size_t out_size, out_sent;

    const bool open = tud_cdc_n_connected(USB_PORT);
    if(!open && !connected) return false;
    if(!bench_try_lock()) return true;

    if(open != connected) {
        connected = open;
        out_size = out_sent = 0;
        bench_sigrok_disconnect(&server);
        bench_give(BenchOwnerUsb);
        if(!open) tud_cdc_n_read_flush(USB_PORT);
    }
    if(!open) {
        bench_unlock();
        return false;
    }

    server.blocked = current_owner != BenchOwnerNone && current_owner != BenchOwnerUsb;
    while(tud_cdc_n_available(USB_PORT)) {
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

    const bool streaming = bench_sigrok_is_streaming(&server);
    if(streaming) {
        if(current_owner != BenchOwnerUsb) {
            bench_take(BenchOwnerUsb);
            bench_kick();
        }
    } else {
        bench_give(BenchOwnerUsb);
    }
    bench_unlock();
    return out_sent < out_size;
}

void bench_init(void) {
    mutex = xSemaphoreCreateMutex();
    configASSERT(mutex);
    bench_sigrok_init(&server);
    const BaseType_t status = xTaskCreate(
        bench_task, "bench", BENCH_TASK_STACK_WORDS, NULL, BENCH_TASK_PRIORITY, &bench_task_handle);
    configASSERT(status == pdPASS);
    (void)status;
}
