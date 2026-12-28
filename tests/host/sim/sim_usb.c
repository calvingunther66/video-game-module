// usb_hid.h without a USB port: tells what would be typed on stdout.
#include "sim_usb.h"
#include "usb_hid.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

bool sim_usb_plugged;
static int held;

static bool tell(const char* what, int a, int b) {
    if(!sim_usb_plugged) return false;
    char line[48];
    snprintf(line, sizeof(line), "hid %s %d %d\n", what, a, b);
    return write(1, line, strlen(line)) > 0;
}

bool usb_hid_ready(void) { return sim_usb_plugged; }
bool usb_hid_key_press(uint16_t k) { held++; return tell("press", k, 0); }
bool usb_hid_key_release(uint16_t k) { held--; return tell("release", k, 0); }
bool usb_hid_consumer(uint16_t u) { return tell("consumer", u, 0); }
bool usb_hid_mouse_move(int8_t dx, int8_t dy) { return tell("move", dx, dy); }
bool usb_hid_mouse_click(uint8_t b, bool down) { return tell("button", b, down); }
bool usb_hid_mouse_scroll(int8_t d) { return tell("scroll", d, 0); }
bool usb_hid_release_all(void) { held = 0; return tell("release-all", 0, 0); }
void usb_hid_release_held(void) { if(held > 0) usb_hid_release_all(); }
uint8_t usb_hid_leds(void) { return 0x05; }
bool usb_hid_flush(void) { return sim_usb_plugged; }

// The "VGM Display" port is a socket, file descriptor 4.
#include "desktop/usb_display.h"
#include "tusb.h"
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <FreeRTOS.h>
#include <task.h>

#define DISPLAY_FD 4
bool sim_viewer_connected;

bool tud_cdc_n_connected(uint8_t port) { (void)port; return sim_viewer_connected; }
uint32_t tud_cdc_n_available(uint8_t port) {
    (void)port;
    int n = 0;
    return ioctl(DISPLAY_FD, FIONREAD, &n) == 0 && n > 0 ? (uint32_t)n : 0;
}
uint32_t tud_cdc_n_read(uint8_t port, void* data, uint32_t size) {
    (void)port;
    const ssize_t n = read(DISPLAY_FD, data, size);
    return n > 0 ? (uint32_t)n : 0;
}
static bool blocked; // until the next call of usb_display_service()
uint32_t tud_cdc_n_write_available(uint8_t port) { (void)port; return blocked ? 0 : 1024; }
uint32_t tud_cdc_n_write(uint8_t port, const void* data, uint32_t size) {
    (void)port;
    const ssize_t n = write(DISPLAY_FD, data, size);
    blocked = n < (ssize_t)size;
    return n > 0 ? (uint32_t)n : 0;
}
uint32_t tud_cdc_n_write_flush(uint8_t port) { (void)port; return 0; }

static void usb_task(void* unused) {
    (void)unused;
    for(;;) {
        blocked = false;
        usb_display_service();
        vTaskDelay(1);
    }
}

void sim_usb_init(void) {
    fcntl(DISPLAY_FD, F_SETFL, O_NONBLOCK);
    xTaskCreate(usb_task, "usb", 4096, NULL, 1, NULL);
}
