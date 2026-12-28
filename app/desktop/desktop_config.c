#include "desktop_config.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

const char* const dt_colours_names[DT_COLOURS_COUNT] = {
    "Flipper", "Orange", "Blue", "Green", "Purple", "White"};
const char* const dt_start_names[DT_START_COUNT] = {"Auto", "Desktop", "Flipper screen"};

void dt_config_default(dt_config_t* config) {
    memset(config, 0, sizeof(*config));
    config->mouse = true;
    static const char* const dock[DT_DOCK_SLOTS] = {
        "Sub-GHz", "NFC", "125 kHz RFID", "Infrared", "iButton", "Bad KB"};
    for(int i = 0; i < DT_DOCK_SLOTS; i++) strcpy(config->dock[i], dock[i]);
}

static void parse_choice(uint8_t* out, const char* value, const char* const* names, int count) {
    for(int i = 0; i < count; i++)
        if(strcasecmp(value, names[i]) == 0) *out = (uint8_t)i;
}

static void parse_bool(bool* out, const char* value) {
    if(strcasecmp(value, "yes") == 0) *out = true;
    if(strcasecmp(value, "no") == 0) *out = false;
}

static void parse_line(dt_config_t* config, char* line) {
    char* value = strstr(line, ": ");
    if(!value) return;
    *value = 0;
    value += 2;
    if(strcmp(line, "Colours") == 0)
        parse_choice(&config->colours, value, dt_colours_names, DT_COLOURS_COUNT);
    else if(strcmp(line, "Start") == 0)
        parse_choice(&config->start, value, dt_start_names, DT_START_COUNT);
    else if(strcmp(line, "Clock_12h") == 0)
        parse_bool(&config->clock_12h, value);
    else if(strcmp(line, "Hidden_files") == 0)
        parse_bool(&config->show_hidden, value);
    else if(strcmp(line, "Mouse") == 0)
        parse_bool(&config->mouse, value);
    else if(strncmp(line, "Dock_", 5) == 0 && line[5] >= '1' && line[5] < '1' + DT_DOCK_SLOTS &&
            !line[6] && strlen(value) < DT_DOCK_ENTRY_MAX)
        strcpy(config->dock[line[5] - '1'], strcmp(value, "-") == 0 ? "" : value);
}

void dt_config_parse(dt_config_t* config, const char* text, size_t size) {
    char line[DT_DOCK_ENTRY_MAX + 16];
    size_t length = 0;
    bool too_long = false;
    for(size_t i = 0; i <= size; i++) {
        const char c = i < size ? text[i] : '\n';
        if(c == '\r') continue;
        if(c != '\n' && c) {
            if(length < sizeof(line) - 1)
                line[length++] = c;
            else
                too_long = true;
            continue;
        }
        line[length] = 0;
        if(!too_long) parse_line(config, line);
        length = 0;
        too_long = false;
    }
}

size_t dt_config_write(const dt_config_t* config, char text[DT_CONFIG_MAX_SIZE + 1]) {
    const size_t room = DT_CONFIG_MAX_SIZE + 1;
    int n = snprintf(
        text,
        room,
        "Filetype: Flipware VGM desktop\nVersion: 1\n"
        "Colours: %s\nStart: %s\nClock_12h: %s\nHidden_files: %s\nMouse: %s\n",
        dt_colours_names[config->colours],
        dt_start_names[config->start],
        config->clock_12h ? "yes" : "no",
        config->show_hidden ? "yes" : "no",
        config->mouse ? "yes" : "no");
    for(int i = 0; i < DT_DOCK_SLOTS && n > 0 && (size_t)n < room; i++) {
        const char* entry = config->dock[i];
        n += snprintf(text + n, room - (size_t)n, "Dock_%d: %s\n", i + 1, entry[0] ? entry : "-");
    }
    return n > 0 && (size_t)n < room ? (size_t)n : 0;
}
