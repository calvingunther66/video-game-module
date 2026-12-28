#pragma once
/*
 * A view of its own that takes the place of the desktop, for what another part
 * of the firmware has to show (a logic analyzer's waveform, say). The desktop
 * goes on behind it: the link, its clock and the Flipper's screen.
 *
 * All callbacks run on the desktop's task. They draw with gfx.h into the
 * whole 320x240 framebuffer, in the palette of desktop.h (DT_C_*), and must
 * not block: the link waits for them. Any may be NULL but render.
 * While the Flipper is locked with a PIN the view is hidden and gets no input.
 */
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    void (*render)(void);
    /* key: USB_DISPLAY_KEY_*. Return false for a key you have no use for: Esc
     * then closes the view. */
    bool (*key)(uint8_t key, bool long_press);
    void (*text)(const char* text); /* typed characters, printable ASCII */
    void (*click)(int x, int y, uint8_t button); /* 0 left, 1 middle, 2 right */
    void (*wheel)(int delta); /* > 0: down */
    void (*closed)(void);
    uint16_t refresh_ms; /* render this often; 0: after input and redraws only */
} desktop_view_t;

/* Callable from any task, the callbacks included. The struct has to stay. */
void desktop_view_open(const desktop_view_t* view);
void desktop_view_close(void);
void desktop_view_redraw(void);
