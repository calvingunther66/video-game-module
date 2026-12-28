#pragma once
/*
 * The desktop's settings, kept on the Flipper's SD card as a small text file
 * of "Key: value" lines. Portable C, no RTOS.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DT_CONFIG_DIR "/ext/apps_data/vgm_desktop"
#define DT_CONFIG_PATH DT_CONFIG_DIR "/desktop.cfg"
/* What fits in one RPC message. */
#define DT_CONFIG_MAX_SIZE 512

#define DT_DOCK_SLOTS 6
#define DT_DOCK_ENTRY_MAX 128

typedef enum {
    DT_COLOURS_FLIPPER, /* what the Flipper is set to send */
    DT_COLOURS_ORANGE,
    DT_COLOURS_BLUE,
    DT_COLOURS_GREEN,
    DT_COLOURS_PURPLE,
    DT_COLOURS_WHITE,
    DT_COLOURS_COUNT,
} dt_colours_t;

typedef enum {
    DT_START_AUTO, /* the desktop while a computer is connected, else the Flipper's screen */
    DT_START_DESKTOP,
    DT_START_MIRROR,
    DT_START_COUNT,
} dt_start_t;

typedef struct {
    uint8_t colours; /* dt_colours_t */
    uint8_t start; /* dt_start_t */
    bool clock_12h;
    bool show_hidden;
    bool mouse; /* clicks on the Flipper's screen press its buttons */
    /* An app's name, the path of a file or app, or "" */
    char dock[DT_DOCK_SLOTS][DT_DOCK_ENTRY_MAX];
} dt_config_t;

extern const char* const dt_colours_names[DT_COLOURS_COUNT];
extern const char* const dt_start_names[DT_START_COUNT];

void dt_config_default(dt_config_t* config);
/* Settings that the text doesn't mention, or gets wrong, keep their value. */
void dt_config_parse(dt_config_t* config, const char* text, size_t size);
/* Returns the text's length, 0 if it doesn't fit in DT_CONFIG_MAX_SIZE. */
size_t dt_config_write(const dt_config_t* config, char text[DT_CONFIG_MAX_SIZE + 1]);
