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
bool usb_hid_flush(void) { return sim_usb_plugged; }
