#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Call before frame_init(), which starts to show gfx_fb, and before the scheduler starts. */
void desktop_task_init(void);

typedef enum {
    DESKTOP_INPUT_KEY,
    DESKTOP_INPUT_TEXT,
    DESKTOP_INPUT_CLICK,
    DESKTOP_INPUT_WHEEL,
} desktop_input_type_t;

#define DESKTOP_INPUT_TEXT_MAX 59

typedef struct {
    desktop_input_type_t type;
    union {
        struct {
            uint8_t key; /* USB_DISPLAY_KEY_* */
            bool long_press;
        };
        struct {
            int16_t x, y;
            uint8_t button; /* 0 left, 1 middle, 2 right */
        };
        int8_t delta;
        char text[DESKTOP_INPUT_TEXT_MAX + 1]; /* printable ASCII */
    };
} desktop_input_t;

/* Thread-safe; drops the event if the queue is full. */
void desktop_task_post_input(const desktop_input_t* input);

/* A remote screen/keyboard (USB display viewer) connected or went away. */
void desktop_task_set_remote(bool connected);
