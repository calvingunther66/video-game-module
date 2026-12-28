#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Brings up the composite CDC+HID TinyUSB device stack (tud_init()) and
// starts the FreeRTOS task that pumps tud_task(). MUST be called before
// stdio_init_all() - see the comment above this call in main.c and in
// tusb_config.h for why (pico_stdio_usb's own stdio_usb_init(), invoked from
// stdio_init_all(), asserts tud_inited() once LIB_TINYUSB_DEVICE is defined).
void usb_hid_init(void);

// Keyboard, mouse and media keys, for coproc_hid.c. Reports go to a queue that
// the USB task empties at the pace of the computer. These calls wait a short,
// bounded time for room in it, and return false when the computer doesn't take
// reports (nothing plugged in, asleep). Call them from one task at a time.

// A computer is plugged in, has set the device up and isn't suspended.
bool usb_hid_ready(void);

// keycode is a USB HID Keyboard/Keypad usage ID, not ASCII.
bool usb_hid_key_press(uint16_t keycode);
bool usb_hid_key_release(uint16_t keycode);

// A usage of the Consumer page (0xE9: volume up...), 0: released.
bool usb_hid_consumer(uint16_t usage);

// button: 0=left, 1=right, 2=middle (matches HID Button usage 1/2/3 - 1).
bool usb_hid_mouse_move(int8_t dx, int8_t dy);
bool usb_hid_mouse_click(uint8_t button, bool down);
bool usb_hid_mouse_scroll(int8_t delta);

// Releases all held keyboard keys, media keys and mouse buttons.
bool usb_hid_release_all(void);

// The same, but only if something is held.
void usb_hid_release_held(void);

// The lights of the keyboard, as the computer last set them: bit 0 Num Lock,
// 1 Caps Lock, 2 Scroll Lock.
uint8_t usb_hid_leds(void);

// Waits until the computer has taken every queued report. False if it stopped
// taking them.
bool usb_hid_flush(void);

#ifdef __cplusplus
}
#endif
