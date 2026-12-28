// TinyUSB HID keyboard, mouse and media key reports, driven from coproc_hid.c.
// See tusb_config.h and app/CMakeLists.txt for how this coexists with the CDC
// based CLI as one composite USB device.
//
// TinyUSB is built here without OS locking, so only the task that runs
// tud_task() may hand it reports. The others put them in a queue.

#include "usb_hid.h"
#include "desktop/usb_display.h"
#include "bench/bench.h"
#include "usb_descriptors.h"

#include <string.h>
#include "tusb.h"
#include <FreeRTOS.h>
#include <queue.h>
#include <task.h>

#define HID_TASK_STACK_SIZE_WORDS 1024
#define HID_QUEUE_LEN             16
// The computer polls every millisecond, so a report that finds no room for
// this long means that it doesn't take any.
#define HID_TIMEOUT_MS 100

typedef struct {
    uint8_t id;
    uint8_t len;
    uint8_t data[8];
} HidReport;

static QueueHandle_t hid_queue;
static volatile bool hid_sending; // taken from the queue, not yet with TinyUSB

// What is held down, so that a report about one key or button can state all of
// them, and so that everything can be released.
static uint8_t kb_modifier;
static uint8_t kb_keys[6]; // non-modifier keycodes; 0 = empty slot
static uint8_t mouse_buttons; // bit0=left, bit1=right, bit2=middle
static uint16_t consumer_usage;
static volatile uint8_t kb_leds; // what the computer says is on

bool usb_hid_ready(void) {
    return tud_ready();
}

static bool hid_send(uint8_t id, const void* data, uint8_t len) {
    HidReport report = {.id = id, .len = len};
    memcpy(report.data, data, len);
    if(!usb_hid_ready()) return false;
    if(xQueueSend(hid_queue, &report, pdMS_TO_TICKS(HID_TIMEOUT_MS)) == pdTRUE) return true;
    // Reports that nobody took would come out at some later time.
    xQueueReset(hid_queue);
    return false;
}

bool usb_hid_flush(void) {
    for(uint32_t waited = 0; uxQueueMessagesWaiting(hid_queue) || hid_sending || !tud_hid_ready();
        waited++) {
        if(!usb_hid_ready() || waited >= HID_TIMEOUT_MS) {
            xQueueReset(hid_queue);
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return true;
}

static bool hid_send_keyboard_report(void) {
    hid_keyboard_report_t report = {.modifier = kb_modifier};
    memcpy(report.keycode, kb_keys, sizeof(kb_keys));
    return hid_send(REPORT_ID_KEYBOARD, &report, sizeof(report));
}

static bool hid_send_mouse_report(int8_t dx, int8_t dy, int8_t wheel) {
    const hid_mouse_report_t report = {.buttons = mouse_buttons, .x = dx, .y = dy, .wheel = wheel};
    return hid_send(REPORT_ID_MOUSE, &report, sizeof(report));
}

// Usage IDs 0xE0-0xE7 (224-231) on the Keyboard/Keypad page are the
// modifier keys (L/R Ctrl, Shift, Alt, GUI) - boot keyboard reports carry
// those as a bitmask, not as keycode-array entries.
static inline bool is_modifier_keycode(uint16_t keycode) {
    return keycode >= 0xE0 && keycode <= 0xE7;
}

bool usb_hid_key_press(uint16_t keycode) {
    if(keycode == 0 || keycode > 0xFF) return false;
    if(is_modifier_keycode(keycode)) {
        kb_modifier |= (uint8_t)(1u << (keycode - 0xE0));
        return hid_send_keyboard_report();
    }

    for(int i = 0; i < 6; i++) {
        if(kb_keys[i] == keycode) return true; // already held
    }
    for(int i = 0; i < 6; i++) {
        if(kb_keys[i] == 0) {
            kb_keys[i] = (uint8_t)keycode;
            return hid_send_keyboard_report();
        }
    }
    // All 6 rollover slots full. Real HID boot-keyboard behavior would send
    // a "phantom state" report (all keycodes = 1); simplest safe behavior
    // here is to just report the failure back up to the job.
    return false;
}

bool usb_hid_key_release(uint16_t keycode) {
    if(is_modifier_keycode(keycode)) {
        kb_modifier &= (uint8_t) ~(1u << (keycode - 0xE0));
        return hid_send_keyboard_report();
    }

    for(int i = 0; i < 6; i++) {
        if(kb_keys[i] && kb_keys[i] == keycode) {
            kb_keys[i] = 0;
            return hid_send_keyboard_report();
        }
    }
    return true; // wasn't held - nothing to do, not an error
}

bool usb_hid_consumer(uint16_t usage) {
    consumer_usage = usage;
    return hid_send(REPORT_ID_CONSUMER, &usage, sizeof(usage));
}

bool usb_hid_mouse_move(int8_t dx, int8_t dy) {
    return hid_send_mouse_report(dx, dy, 0);
}

bool usb_hid_mouse_click(uint8_t button, bool down) {
    if(button > 2) return false;
    if(down) {
        mouse_buttons |= (uint8_t)(1u << button);
    } else {
        mouse_buttons &= (uint8_t) ~(1u << button);
    }
    return hid_send_mouse_report(0, 0, 0);
}

bool usb_hid_mouse_scroll(int8_t delta) {
    return hid_send_mouse_report(0, 0, delta);
}

bool usb_hid_release_all(void) {
    kb_modifier = 0;
    memset(kb_keys, 0, sizeof(kb_keys));
    mouse_buttons = 0;
    const bool keyboard = hid_send_keyboard_report();
    const bool mouse = hid_send_mouse_report(0, 0, 0);
    const bool consumer = usb_hid_consumer(0);
    return keyboard && mouse && consumer;
}

void usb_hid_release_held(void) {
    static const uint8_t none[sizeof(kb_keys)];
    if(kb_modifier || mouse_buttons || consumer_usage || memcmp(kb_keys, none, sizeof(none))) {
        usb_hid_release_all();
    }
}

//--------------------------------------------------------------------+
// Mandatory (non-weak) TinyUSB HID callbacks. The VGM has no GET_REPORT
// data to offer. The computer sends the state of the keyboard's lights as an
// output report.
//--------------------------------------------------------------------+

uint16_t tud_hid_get_report_cb(
    uint8_t instance,
    uint8_t report_id,
    hid_report_type_t report_type,
    uint8_t* buffer,
    uint16_t reqlen) {
    (void)instance;
    (void)report_id;
    (void)report_type;
    (void)buffer;
    (void)reqlen;
    return 0;
}

void tud_hid_set_report_cb(
    uint8_t instance,
    uint8_t report_id,
    hid_report_type_t report_type,
    uint8_t const* buffer,
    uint16_t bufsize) {
    (void)instance;
    if(report_type == HID_REPORT_TYPE_OUTPUT && report_id == REPORT_ID_KEYBOARD && bufsize) {
        kb_leds = buffer[0];
    }
}

uint8_t usb_hid_leds(void) {
    return kb_leds;
}

//--------------------------------------------------------------------+
// Device stack lifecycle
//--------------------------------------------------------------------+

static void hid_service(void) {
    static HidReport report;
    if(!hid_sending) {
        // Set before the queue is seen to be empty, see usb_hid_flush().
        hid_sending = true;
        if(xQueueReceive(hid_queue, &report, 0) != pdTRUE) {
            hid_sending = false;
            return;
        }
    }
    if(!tud_ready()) {
        hid_sending = false; // unplugged: drop it
    } else if(tud_hid_ready() && tud_hid_report(report.id, report.data, report.len)) {
        hid_sending = false;
    }
}

static void usb_hid_task(void* unused_arg) {
    (void)unused_arg;
    for(;;) {
        tud_task();
        hid_service();
        // Same task as tud_task(): TinyUSB here has no OS locking.
        usb_display_service();
        // While captured data waits for the computer, only make room for other
        // tasks: a delay would cost most of the speed of the port.
        if(bench_usb_service()) {
            taskYIELD();
        } else {
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }
}

void usb_hid_init(void) {
    hid_queue = xQueueCreate(HID_QUEUE_LEN, sizeof(HidReport));
    configASSERT(hid_queue);

    // RP2040 has exactly one USB device-capable port.
    tud_init(0);

    TaskHandle_t task_handle = NULL;
    BaseType_t status = xTaskCreate(
        usb_hid_task, "usb_hid_task", HID_TASK_STACK_SIZE_WORDS, NULL, 1, &task_handle);
    configASSERT(status == pdPASS);
    (void)status;
}
