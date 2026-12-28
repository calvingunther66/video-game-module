/*
 * Firmware glue for the desktop: owns its state, turns what the Flipper sends
 * and what the user does into changes of it, and redraws the framebuffer that
 * core 1 scans out and usb_display.c streams.
 *
 * The listener functions run on the UART task, everything about input and
 * drawing on the desktop's own; the lock guards what they share. Functions
 * that end in _locked expect it to be held. Sending keys to the Flipper lets go
 * of it for a while if there are many.
 */
#include "desktop_task.h"

#include <FreeRTOS.h>
#include <queue.h>
#include <semphr.h>
#include <task.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "bitmaps.h"
#include "desktop.h"
#include "desktop_link.h"
#include "desktop_view.h"
#include "uart.h"
#include "usb_display.h"

#define DESKTOP_TASK_STACK_WORDS (2048)
#define CLOCK_POLL_MS (10000)
#define SD_POLL_MS (15000)
#define POWER_POLL_MS (30000)
#define RAINBOW_STEP_MS (100)
#define RAINBOW_TURN_MS (12000)
#define FIND_PAUSE_MS (1000)

/* Rows to have loaded beyond those on the screen. */
#define FILES_MARGIN 8

#define DIRTY_FULL (1u << 0)
#define DIRTY_FLIPPER (1u << 1)
#define COLOURS_CHANGED (1u << 2)
#define INPUT_PENDING (1u << 3)
#define VIEW_CHANGED (1u << 4)
#define SESSION_STARTED (1u << 5) /* and not locked: ask for everything */
#define INPUT_QUEUE_LEN 16

/* What a menu item or text dialog does (dt_dialog_t's action). */
enum {
    ACT_CANCEL,
    ACT_OPEN,
    ACT_RENAME,
    ACT_NEW_FOLDER,
    ACT_DELETE,
    ACT_DELETE_YES,
    ACT_DELETE_ALL_YES,
    ACT_PIN,
    ACT_RESET_YES,
    ACT_PIN_AT, /* and the DT_DOCK_SLOTS - 1 after it */
};

typedef enum {
    FILE_OP_NONE,
    FILE_OP_CHECK_NAME, /* before a rename: the Flipper would replace a file */
    FILE_OP_RENAME,
    FILE_OP_MKDIR,
    FILE_OP_DELETE,
} file_op_t;

static desktop_state_t state;
static SemaphoreHandle_t lock;
static TaskHandle_t task;
static QueueHandle_t input_queue;

static bool flipware; /* the Flipper takes typed text */
static bool typing; /* the last keys went into a text on the Flipper */

/* Command IDs of the answers we wait for; 0: none. */
static uint32_t locked_id, list_id, info_id, config_read_id, config_write_id, start_id, file_id;
static bool config_loaded;

static dt_files_scan_t scan;
static bool scan_selects; /* select the entry at the anchor when done */
static char find[24]; /* what was typed to find a file */
static TickType_t find_at;
static bool find_waits; /* it was typed while the folder was on its way */

static file_op_t file_op;
static char op_path[DT_PATH_MAX]; /* the file that a menu or dialog is about */
static bool op_is_dir;
static char op_new_path[DT_PATH_MAX];

static uint32_t colour_bg, colour_fg; /* as the Flipper sends them */

static const desktop_view_t* view;
static const desktop_view_t* volatile view_wanted;

static void notify(uint32_t bits) {
    if(task && bits) xTaskNotify(task, bits, eSetBits);
}

static void take(void) {
    xSemaphoreTake(lock, portMAX_DELAY);
}

static void give(void) {
    xSemaphoreGive(lock);
}

static void status_locked(const char* text) {
    snprintf(state.status, sizeof(state.status), "%s", text);
}

/* "Deleted <name>": the start of a long name is enough. */
static void status_about_locked(const char* text, const char* name) {
    snprintf(state.status, sizeof(state.status), "%s %.40s", text, name);
}

static const char* base_name(const char* path) {
    const char* slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/* false: too long for the Flipper */
static bool join_path(char* out, const char* dir, const char* name) {
    const int n = snprintf(out, DT_PATH_MAX, "%s/%s", dir, name);
    return n > 0 && n < DT_PATH_MAX;
}

/* ---- colours ---- */

/* ScreenFrameColor in Flipware's lib/momentum/settings.h: mode, then r, g, b. */
#define COLOUR_CUSTOM 1
#define COLOUR_RAINBOW 2

static uint32_t rainbow(TickType_t now) {
    const uint32_t at = (now * portTICK_PERIOD_MS) % RAINBOW_TURN_MS * (6 * 256) / RAINBOW_TURN_MS;
    const uint32_t up = at % 256, down = 255 - up;
    switch(at / 256) {
    case 0: return 255u << 16 | up << 8;
    case 1: return down << 16 | 255u << 8;
    case 2: return 255u << 8 | up;
    case 3: return down << 8 | 255u;
    case 4: return up << 16 | 255u;
    default: return 255u << 16 | down;
    }
}

static uint32_t flipper_colour(uint32_t value, uint32_t normal, TickType_t now) {
    if((value & 255) == COLOUR_RAINBOW) return rainbow(now);
    if((value & 255) != COLOUR_CUSTOM) return normal;
    return (value >> 8 & 255) << 16 | (value >> 16 & 255) << 8 | value >> 24;
}

static bool has_rainbow_locked(void) {
    return state.config.colours == DT_COLOURS_FLIPPER &&
           ((colour_bg & 255) == COLOUR_RAINBOW || (colour_fg & 255) == COLOUR_RAINBOW);
}

static void apply_colours_locked(TickType_t now) {
    static const uint32_t presets[DT_COLOURS_COUNT] = {
        [DT_COLOURS_ORANGE] = DT_ORANGE,
        [DT_COLOURS_BLUE] = 0x3a9bff,
        [DT_COLOURS_GREEN] = 0x3ddc84,
        [DT_COLOURS_PURPLE] = 0xb27bff,
        [DT_COLOURS_WHITE] = 0xf4f4f4,
    };
    if(state.config.colours == DT_COLOURS_FLIPPER)
        desktop_set_colours(
            flipper_colour(colour_bg, DT_ORANGE, now), flipper_colour(colour_fg, 0, now));
    else
        desktop_set_colours(presets[state.config.colours], 0);
}

/* ---- the folder ---- */

static void scan_locked(bool up, const dt_file_t* anchor, bool selects) {
    dt_files_scan_begin(&scan, up, anchor);
    scan_selects = selects;
    list_id = desktop_link_storage_list(state.cwd);
    if(!list_id) {
        dt_files_scan_cancel(&scan);
        state.files_loading = false;
    }
}

/* select: the folder that we come from, or NULL */
static void open_dir_locked(const char* path, const char* select) {
    if(path != state.cwd) snprintf(state.cwd, sizeof(state.cwd), "%s", path);
    dt_files_clear(&state.files);
    state.file_sel = state.file_scroll = 0;
    state.files_loading = true;
    find[0] = 0;
    find_waits = false;
    const dt_file_t from = {.name = (char*)select, .is_dir = true};
    scan_locked(false, select ? &from : NULL, select != NULL);
}

static void open_parent_locked(void) {
    if(desktop_is_root(state.cwd)) return;
    char* slash = strrchr(state.cwd, '/');
    char from[DT_PATH_MAX];
    snprintf(from, sizeof(from), "%s", slash + 1);
    *slash = 0;
    open_dir_locked(state.cwd, from);
}

/* The folder may have changed: list it again, and stay where we are. */
static void reload_dir_locked(void) {
    const int at = state.file_scroll - state.files.before - FILES_MARGIN;
    scan_locked(false, at > 0 && at < state.files.count ? &state.files.item[at] : NULL, false);
}

/* Lists the folder again if rows near those on the screen aren't loaded. */
static void load_around_locked(void) {
    desktop_files_clamp(&state);
    const dt_files_t* f = &state.files;
    if(list_id || state.files_loading || f->count == 0) return;
    /* Rows as positions in the folder: without "..". */
    const int first = state.file_scroll - (desktop_files_rows(&state) - f->total);
    int from = first - FILES_MARGIN, to = first + desktop_files_visible(&state) + FILES_MARGIN;
    if(from < 0) from = 0;
    if(to > f->total) to = f->total;
    /* The margin alone is no reason: a new window starts just there. */
    if(from >= f->before && to <= f->before + f->count) return;

    if(to <= DT_FILES_WINDOW) {
        scan_locked(false, NULL, false);
    } else if(from >= f->total - DT_FILES_WINDOW) {
        scan_locked(true, NULL, false);
    } else {
        const bool up = from < f->before;
        int at = (up ? to - 1 : from) - f->before;
        if(at < 0) at = 0;
        if(at > f->count - 1) at = f->count - 1;
        scan_locked(up, &f->item[at], false);
    }
}

/* Selects the first entry that starts with what was typed. */
static void search_locked(void) {
    const dt_files_t* f = &state.files;
    for(int i = 0; i < f->count; i++) {
        if(strncasecmp(f->item[i].name, find, strlen(find)) != 0) continue;
        state.file_sel = desktop_files_rows(&state) - f->total + f->before + i;
        load_around_locked();
        return;
    }
    if(f->count == f->total) return;
    const dt_file_t file = {.name = find};
    scan_locked(false, &file, true);
}

static void list_done_locked(void) {
    const bool selects = scan_selects, by_folder = scan.anchor.is_dir;
    const bool out_of_memory = scan.out_of_memory;
    dt_files_scan_end(&scan, &state.files);
    list_id = 0;
    state.files_loading = false;
    state.sd_present = true;
    dt_files_t* f = &state.files;
    if(out_of_memory) {
        f->total = f->before + f->count; /* so that nobody waits for the rest */
        status_locked("Too little memory for the whole folder");
    }
    if(selects) {
        if(find[0] && !by_folder &&
           (!f->count || strncasecmp(f->item[0].name, find, strlen(find)) != 0)) {
            const dt_file_t folder = {.name = find, .is_dir = true}; /* no such file */
            scan_locked(false, &folder, true);
            return;
        }
        state.file_sel = desktop_files_rows(&state) - f->total + f->before;
        state.file_scroll = state.file_sel - desktop_files_visible(&state) / 2;
    }
    load_around_locked();
    if(find_waits) {
        find_waits = false;
        search_locked();
    }
}

static void find_file_locked(const char* text) {
    const TickType_t now = xTaskGetTickCount();
    if(now - find_at > pdMS_TO_TICKS(FIND_PAUSE_MS)) find[0] = 0;
    find_at = now;
    const size_t n = strlen(find);
    snprintf(find + n, sizeof(find) - n, "%s", text);
    if(state.files_loading)
        find_waits = true;
    else
        search_locked();
}

/* ---- settings file ---- */

static void save_config_locked(void) {
    char text[DT_CONFIG_MAX_SIZE + 1];
    const size_t size = dt_config_write(&state.config, text);
    if(size == 0) return; /* pin_locked() sees to it that it fits */
    desktop_link_storage_mkdir("/ext/apps_data");
    desktop_link_storage_mkdir(DT_CONFIG_DIR);
    config_write_id = desktop_link_storage_write(DT_CONFIG_PATH, text, size);
    if(!config_write_id) status_locked("The settings could not be saved");
}

static void apply_start_locked(void) {
    const bool desktop = state.config.start == DT_START_DESKTOP ||
                         (state.config.start == DT_START_AUTO && state.input_ready);
    if(!desktop) {
        state.focus = DT_FOCUS_MIRROR;
        state.dialog.kind = DT_DIALOG_NONE;
        state.settings_open = false;
    } else if(state.focus == DT_FOCUS_MIRROR) {
        state.focus = DT_FOCUS_FLIPPER;
    }
}

/* ---- what the Flipper sends ---- */

static void forget_requests_locked(void) {
    locked_id = list_id = info_id = config_read_id = config_write_id = start_id = file_id = 0;
    file_op = FILE_OP_NONE;
    dt_files_scan_cancel(&scan);
    state.files_loading = false;
}

static void on_link_state(bool up, bool is_flipware) {
    take();
    forget_requests_locked();
    state.link_up = up;
    state.locked = false;
    flipware = is_flipware;
    typing = false;
    if(up) {
        desktop_link_simple(PB_Main_desktop_status_subscribe_request_tag);
        locked_id = desktop_link_simple(PB_Main_desktop_is_locked_request_tag);
    } else {
        state.have_frame = false;
        bitmap_xbm_to_screen_frame(
            state.frame, bitmap_default_screen, FLIPPER_SCREEN_WIDTH, FLIPPER_SCREEN_HEIGHT);
        state.frame_orientation = 0;
        state.battery_pct = state.battery_health_pct = state.battery_cycles = -1;
        state.charging = false;
        state.have_clock = false;
        state.sd_present = false;
        state.dialog.kind = DT_DIALOG_NONE;
        dt_files_clear(&state.files);
        config_loaded = false; /* it may be another Flipper next time */
    }
    give();
    notify(DIRTY_FULL);
}

static uint32_t on_locked_answer_locked(bool locked) {
    const bool was = state.locked;
    state.locked = locked;
    locked_id = 0;
    if(!locked) return DIRTY_FULL | SESSION_STARTED;
    if(!was) {
        forget_requests_locked();
        state.dialog.kind = DT_DIALOG_NONE;
        state.settings_open = false;
        state.status[0] = 0;
    }
    return DIRTY_FULL;
}

static uint32_t on_power_locked(const char* key, const char* value) {
    if(strcmp(key, "charge_level") == 0) {
        state.battery_pct = atoi(value);
    } else if(strcmp(key, "charge_state") == 0) {
        state.charging = strcmp(value, "charging") == 0;
    } else if(strcmp(key, "battery_health") == 0) {
        state.battery_health_pct = atoi(value);
    } else if(strcmp(key, "battery_cycles") == 0) {
        /* Sent since Flipware power info format 2.2; absent on older firmware. */
        state.battery_cycles = atoi(value);
    } else {
        return 0; // other keys don't change the screen
    }
    return DIRTY_FULL;
}

static uint32_t on_list_locked(const PB_Main* m) {
    if(m->command_status != PB_CommandStatus_OK) {
        dt_files_scan_cancel(&scan);
        list_id = 0;
        state.files_loading = false;
        if(desktop_is_root(state.cwd)) {
            state.sd_present = false;
            dt_files_clear(&state.files);
        } else {
            status_about_locked("Cannot open", base_name(state.cwd));
            open_parent_locked();
        }
        return DIRTY_FULL;
    }
    if(m->which_content == PB_Main_storage_list_response_tag) {
        const PB_Storage_ListResponse* list = &m->content.storage_list_response;
        for(pb_size_t i = 0; i < list->file_count; i++) {
            const PB_Storage_File* f = &list->file[i];
            // Dot entries (.fseventsd, .Spotlight-V100, ...) are hidden, as in
            // the Flipper's own file browser.
            if(!f->name || (f->name[0] == '.' && !state.config.show_hidden)) continue;
            dt_files_scan_add(&scan, f->name, f->type == PB_Storage_File_FileType_DIR, f->size);
        }
    }
    if(m->has_next) return 0;
    list_done_locked();
    return DIRTY_FULL;
}

static uint32_t on_storage_info_locked(const PB_Main* m) {
    const bool was = state.sd_present;
    info_id = 0;
    state.sd_present = m->command_status == PB_CommandStatus_OK;
    if(state.sd_present) {
        state.sd_free_mb = (uint32_t)(m->content.storage_info_response.free_space >> 20);
        if(!was && !list_id) open_dir_locked("/ext", NULL);
    } else if(was) {
        dt_files_clear(&state.files);
        snprintf(state.cwd, sizeof(state.cwd), "/ext");
    }
    return DIRTY_FULL;
}

static uint32_t on_config_locked(const PB_Main* m) {
    if(m->command_status == PB_CommandStatus_OK &&
       m->which_content == PB_Main_storage_read_response_tag &&
       m->content.storage_read_response.has_file && m->content.storage_read_response.file.data) {
        const pb_bytes_array_t* data = m->content.storage_read_response.file.data;
        const bool hidden = state.config.show_hidden;
        dt_config_parse(&state.config, (const char*)data->bytes, data->size);
        if(hidden != state.config.show_hidden) reload_dir_locked();
    }
    config_read_id = 0; /* what comes after the first part is no settings of ours */
    config_loaded = true;
    apply_start_locked();
    return DIRTY_FULL | COLOURS_CHANGED;
}

static const char* storage_problem(PB_CommandStatus status) {
    switch(status) {
    case PB_CommandStatus_ERROR_STORAGE_EXIST: return "that name is taken";
    case PB_CommandStatus_ERROR_STORAGE_NOT_EXIST: return "it's gone";
    case PB_CommandStatus_ERROR_STORAGE_DENIED: return "not allowed";
    case PB_CommandStatus_ERROR_STORAGE_ALREADY_OPEN: return "it's in use";
    case PB_CommandStatus_ERROR_STORAGE_INVALID_NAME: return "that name won't do";
    case PB_CommandStatus_ERROR_STORAGE_NOT_READY: return "no SD card";
    default: return "SD card error";
    }
}

static void menu_begin_locked(const char* title, const char* message);
static void menu_add_locked(const char* label, uint8_t action);

static uint32_t on_file_op_locked(const PB_Main* m) {
    const file_op_t op = file_op;
    const PB_CommandStatus status = m->command_status;
    file_op = FILE_OP_NONE;
    file_id = 0;

    if(op == FILE_OP_CHECK_NAME && status == PB_CommandStatus_ERROR_STORAGE_NOT_EXIST) {
        file_id = desktop_link_storage_rename(op_path, op_new_path);
        file_op = file_id ? FILE_OP_RENAME : FILE_OP_NONE;
        return 0;
    }
    if(op == FILE_OP_DELETE && status == PB_CommandStatus_ERROR_STORAGE_DIR_NOT_EMPTY) {
        char message[DT_PATH_MAX + 24];
        snprintf(message, sizeof(message), "Everything in \"%s\" goes too", base_name(op_path));
        menu_begin_locked("The folder isn't empty", message);
        menu_add_locked("Cancel", ACT_CANCEL);
        menu_add_locked("Delete it all", ACT_DELETE_ALL_YES);
        state.status[0] = 0;
        return DIRTY_FULL;
    }

    if(op == FILE_OP_CHECK_NAME || status != PB_CommandStatus_OK) {
        /* CHECK_NAME answered OK: the name is taken. A text dialog stays, so
         * that another one can be typed. */
        snprintf(
            state.status,
            sizeof(state.status),
            "%s: %s",
            op == FILE_OP_DELETE ? "Not deleted" : op == FILE_OP_MKDIR ? "Not made" : "Not renamed",
            storage_problem(
                status == PB_CommandStatus_OK ? PB_CommandStatus_ERROR_STORAGE_EXIST : status));
        if(op == FILE_OP_DELETE) reload_dir_locked(); /* some of it may be gone */
        return DIRTY_FULL;
    }

    state.dialog.kind = DT_DIALOG_NONE;
    if(op == FILE_OP_DELETE) {
        status_about_locked("Deleted", base_name(op_path));
        reload_dir_locked();
    } else {
        status_about_locked(op == FILE_OP_MKDIR ? "Made" : "Renamed to", base_name(op_new_path));
        const dt_file_t file = {
            .name = (char*)base_name(op_new_path), .is_dir = op == FILE_OP_MKDIR || op_is_dir};
        find[0] = 0;
        scan_locked(false, &file, true);
    }
    return DIRTY_FULL;
}

static uint32_t on_app_started_locked(const PB_Main* m) {
    start_id = 0;
    if(m->command_status == PB_CommandStatus_OK) return 0;
    status_locked(
        m->command_status == PB_CommandStatus_ERROR_APP_SYSTEM_LOCKED ?
            "Close the app on the Flipper first" :
            "The Flipper couldn't start it");
    return DIRTY_FULL;
}

static uint32_t on_answer_locked(const PB_Main* m) {
    const uint32_t id = m->command_id;
    // A locked Flipper refuses this one if it isn't locked: OK means locked.
    if(id == locked_id) return on_locked_answer_locked(m->command_status == PB_CommandStatus_OK);
    if(id == list_id) return on_list_locked(m);
    if(id == info_id) return on_storage_info_locked(m);
    if(id == config_read_id) return on_config_locked(m);
    if(id == file_id) return on_file_op_locked(m);
    if(id == start_id) return on_app_started_locked(m);
    if(id == config_write_id) {
        config_write_id = 0;
        if(m->command_status == PB_CommandStatus_OK) return 0;
        status_locked("The settings could not be saved");
        return DIRTY_FULL;
    }
    if(m->command_status != PB_CommandStatus_OK) return 0;

    if(m->which_content == PB_Main_system_get_datetime_response_tag) {
        const PB_System_DateTime* t = &m->content.system_get_datetime_response.datetime;
        state.have_clock = m->content.system_get_datetime_response.has_datetime;
        state.hour = t->hour % 24u;
        state.minute = t->minute % 60u;
        return DIRTY_FULL;
    }
    if(m->which_content == PB_Main_system_power_info_response_tag) {
        const PB_System_PowerInfoResponse* p = &m->content.system_power_info_response;
        return p->key && p->value ? on_power_locked(p->key, p->value) : 0;
    }
    return 0;
}

static void on_link_message(const PB_Main* m) {
    uint32_t bits = 0;
    take();
    if(m->which_content == PB_Main_gui_screen_frame_tag) {
        const PB_Gui_ScreenFrame* f = &m->content.gui_screen_frame;
        if(f->data && f->data->size == sizeof(state.frame)) {
            bits = state.have_frame ? DIRTY_FLIPPER : DIRTY_FULL;
            const uint8_t orientation = (uint8_t)f->orientation <= 3 ? (uint8_t)f->orientation : 0;
            if(orientation != state.frame_orientation) bits = DIRTY_FULL;
            memcpy(state.frame, f->data->bytes, sizeof(state.frame));
            state.frame_orientation = orientation;
            state.have_frame = true;
            if(f->bg_color != colour_bg || f->fg_color != colour_fg) {
                colour_bg = f->bg_color;
                colour_fg = f->fg_color;
                bits |= COLOURS_CHANGED;
            }
        }
    } else if(m->which_content == PB_Main_desktop_status_tag) {
        /* It says "locked" without a PIN, too, so ask. */
        if(!locked_id) locked_id = desktop_link_simple(PB_Main_desktop_is_locked_request_tag);
    } else if(m->command_id) {
        bits = on_answer_locked(m);
    }
    give();
    notify(bits);
}

/* The splash screen, before there is a session. */
static void on_link_picture(const uint8_t* data) {
    take();
    memcpy(state.frame, data, sizeof(state.frame));
    state.frame_orientation = 0;
    state.have_frame = true;
    give();
    notify(DIRTY_FULL);
}

/* ---- the Flipper's keys ---- */

/* The link's queue is full for a moment after much typing. Lets the UART task,
 * which may want the lock, get on with it. false: give up. */
static bool wait_for_link_locked(int* tries) {
    if(!state.link_up || ++*tries > 200) return false;
    give();
    vTaskDelay(pdMS_TO_TICKS(2));
    take();
    return true;
}

static void send_character_locked(uint8_t character) {
    int tries = 0;
    while(!desktop_link_ascii(character) && wait_for_link_locked(&tries))
        ;
}

static void send_button_locked(uint8_t button, bool long_press) {
    const uint8_t types[] = {
        PB_Gui_InputType_PRESS,
        long_press ? PB_Gui_InputType_LONG : PB_Gui_InputType_SHORT,
        PB_Gui_InputType_RELEASE,
    };
    int tries = 0;
    for(int i = 0; i < 3; i++)
        while(!desktop_link_input(button, types[i]) && wait_for_link_locked(&tries))
            ;
}

/*
 * RPC input is tagged as software, so the Flipper doesn't remap keys for
 * rotated screens and arrows stay in the logical directions we draw.
 *
 * Flipware's text fields take characters, among them Enter, Backspace and
 * left/right for the cursor. Anywhere else those act as the buttons, but not
 * in apps that watch the buttons themselves, like some games. So Enter and
 * left/right go out as characters only after some typing; Backspace always
 * does, since Esc is there for Back.
 */
static void flipper_key_locked(uint8_t key, bool long_press) {
    uint8_t button = 0, character = 0;
    switch(key) {
    case USB_DISPLAY_KEY_UP: button = PB_Gui_InputKey_UP; break;
    case USB_DISPLAY_KEY_DOWN: button = PB_Gui_InputKey_DOWN; break;
    case USB_DISPLAY_KEY_LEFT: button = PB_Gui_InputKey_LEFT; character = 0x14; break;
    case USB_DISPLAY_KEY_RIGHT: button = PB_Gui_InputKey_RIGHT; character = 0x13; break;
    case USB_DISPLAY_KEY_ENTER: button = PB_Gui_InputKey_OK; character = '\r'; break;
    case USB_DISPLAY_KEY_ESC: button = PB_Gui_InputKey_BACK; break;
    case USB_DISPLAY_KEY_BACKSPACE: button = PB_Gui_InputKey_BACK; character = '\b'; break;
    default: return;
    }
    if(flipware && !long_press && character && (typing || key == USB_DISPLAY_KEY_BACKSPACE)) {
        send_character_locked(character);
        typing = key != USB_DISPLAY_KEY_ENTER;
        return;
    }
    typing = false;
    send_button_locked(button, long_press);
}

static void flipper_text_locked(const char* text) {
    if(!flipware) {
        status_locked("Typing needs Flipware on the Flipper");
        return;
    }
    for(; *text; text++) send_character_locked((uint8_t)*text);
    typing = true;
}

static void flipper_click_locked(uint8_t button) {
    typing = false;
    send_button_locked(button == 2 ? PB_Gui_InputKey_BACK : PB_Gui_InputKey_OK, button == 1);
}

static void flipper_wheel_locked(int delta) {
    typing = false;
    const uint8_t key = delta < 0 ? PB_Gui_InputKey_UP : PB_Gui_InputKey_DOWN;
    delta = abs(delta);
    for(int i = 0; i < delta && i < 5; i++) send_button_locked(key, false);
}

/* ---- opening files ---- */

static void start_app_locked(const char* app, const char* args, const char* label) {
    start_id = desktop_link_app_start(app, args);
    if(!start_id) {
        status_locked("The Flipper isn't connected");
        return;
    }
    status_about_locked("Starting", label);
    state.focus = DT_FOCUS_FLIPPER;
}

/*
 * File associations, the same ones the Flipper's Archive app uses
 * (archive_get_flipper_app_name). The app gets the file path as its args;
 * a .fap is started by its own path. Firmware update manifests (.fuf) are
 * left out on purpose: no updates one Enter away from the desktop.
 */
typedef struct {
    const char* what; /* an extension, or a folder */
    const char* app;
} assoc_t;

static const assoc_t file_assoc[] = {
    {".sub", "Sub-GHz"},
    {".nfc", "NFC"},
    {".rfid", "125 kHz RFID"},
    {".ir", "Infrared"},
    {".ibtn", "iButton"},
    {".js", "/ext/apps/assets/js_app.fap"}, /* JS Runner is a FAP in Momentum */
    {".wav", "/ext/apps/Media/wav_player.fap"},
    {".mag", "/ext/apps/GPIO/magspoof.fap"},
    {".xr", "/ext/apps/Infrared/xremote.fap"},
    {".picopass", "/ext/apps/NFC/picopass.fap"},
    {".psf", "/ext/apps/Sub-Ghz/proto_pirate.fap"},
    {".img", "/ext/apps/USB/mass_storage.fap"},
};

/* Folder-dependent .txt files, as in archive_files.c; others open as text. */
static const assoc_t txt_assoc[] = {
    {"/ext/badusb", "Bad KB"},
    {"/ext/subghz/playlist", "/ext/apps/Sub-Ghz/subghz_playlist.fap"},
    {"/ext/subghz/remote", "/ext/apps/Sub-Ghz/subghz_remote.fap"},
    {"/ext/infrared/remote", "/ext/apps/Infrared/ir_remote.fap"},
};

static bool in_folder(const char* path, const char* folder) {
    const size_t n = strlen(folder);
    return strncmp(path, folder, n) == 0 && path[n] == '/';
}

static void open_file_locked(const char* path) {
    const char* name = base_name(path);
    const char* ext = strrchr(name, '.');
    if(!ext) ext = "";

    if(strcasecmp(ext, ".fap") == 0) {
        start_app_locked(path, "", name);
        return;
    }
    if(strcasecmp(ext, ".txt") == 0) {
        const char* app = "/ext/apps/Tools/text_viewer.fap";
        for(size_t i = 0; i < sizeof(txt_assoc) / sizeof(txt_assoc[0]); i++)
            if(in_folder(path, txt_assoc[i].what)) app = txt_assoc[i].app;
        start_app_locked(app, path, name);
        return;
    }
    for(size_t i = 0; i < sizeof(file_assoc) / sizeof(file_assoc[0]); i++) {
        if(strcasecmp(ext, file_assoc[i].what) == 0) {
            start_app_locked(file_assoc[i].app, path, name);
            return;
        }
    }
    snprintf(state.status, sizeof(state.status), "No app for %.40s files", ext[0] ? ext : "these");
}

static void activate_file_locked(void) {
    const dt_file_t* f = state.files_loading ? NULL : desktop_files_at(&state, state.file_sel);
    char path[DT_PATH_MAX];
    if(!f) return;
    if(strcmp(f->name, "..") == 0)
        open_parent_locked();
    else if(!join_path(path, state.cwd, f->name))
        status_locked("That path is too long for the Flipper");
    else if(f->is_dir)
        open_dir_locked(path, NULL);
    else
        open_file_locked(path);
}

static void activate_dock_locked(void) {
    if(state.dock_sel == DT_DOCK_SLOTS) {
        state.settings_open = true;
        state.setting_sel = 0;
        return;
    }
    const char* entry = state.config.dock[state.dock_sel];
    char label[DT_DOCK_ENTRY_MAX];
    if(entry[0] == '/')
        open_file_locked(entry);
    else if(entry[0])
        start_app_locked(entry, "", desktop_app_label(entry, label, sizeof(label)));
}

/* ---- menus and dialogs ---- */

static void menu_begin_locked(const char* title, const char* message) {
    dt_dialog_t* d = &state.dialog;
    memset(d, 0, sizeof(*d));
    d->kind = DT_DIALOG_MENU;
    d->title = title;
    snprintf(d->message, sizeof(d->message), "%s", message);
}

static void menu_add_locked(const char* label, uint8_t action) {
    dt_dialog_t* d = &state.dialog;
    d->item[d->count].label = label;
    d->item[d->count++].action = action;
}

static void text_begin_locked(const char* title, const char* text, uint8_t action) {
    dt_dialog_t* d = &state.dialog;
    memset(d, 0, sizeof(*d));
    d->kind = DT_DIALOG_TEXT;
    d->title = title;
    d->action = action;
    snprintf(d->text, sizeof(d->text), "%s", text);
    d->cursor = (int)strlen(d->text);
}

static void file_menu_locked(void) {
    const dt_file_t* f = desktop_files_at(&state, state.file_sel);
    if(state.files_loading || !state.sd_present || file_op != FILE_OP_NONE) return;
    static char title[40];
    if(f && strcmp(f->name, "..") != 0) {
        if(!join_path(op_path, state.cwd, f->name)) {
            status_locked("That path is too long for the Flipper");
            return;
        }
        op_is_dir = f->is_dir;
        snprintf(title, sizeof(title), "%s", f->name);
        menu_begin_locked(title, "");
        menu_add_locked("Open", ACT_OPEN);
        menu_add_locked("Rename...", ACT_RENAME);
        menu_add_locked("Delete...", ACT_DELETE);
        if(!f->is_dir) menu_add_locked("Put under Apps...", ACT_PIN);
    } else {
        menu_begin_locked("This folder", "");
    }
    menu_add_locked("New folder...", ACT_NEW_FOLDER);
}

static void pin_menu_locked(void) {
    static char labels[DT_DOCK_SLOTS][32];
    menu_begin_locked("In place of", "");
    for(int i = 0; i < DT_DOCK_SLOTS; i++) {
        char label[DT_DOCK_ENTRY_MAX];
        desktop_app_label(state.config.dock[i], label, sizeof(label));
        snprintf(labels[i], sizeof(labels[i]), "%d  %.26s", i + 1,
                 desktop_app_label(state.config.dock[i], label, sizeof(label)));
        menu_add_locked(labels[i], (uint8_t)(ACT_PIN_AT + i));
    }
}

static void pin_locked(int slot, const char* entry) {
    char old[DT_DOCK_ENTRY_MAX], text[DT_CONFIG_MAX_SIZE + 1];
    if(strlen(entry) < DT_DOCK_ENTRY_MAX) {
        strcpy(old, state.config.dock[slot]);
        strcpy(state.config.dock[slot], entry);
        if(dt_config_write(&state.config, text)) {
            save_config_locked();
            return;
        }
        strcpy(state.config.dock[slot], old);
    }
    status_locked("That path is too long to keep");
}

static void delete_locked(bool recursive) {
    file_id = desktop_link_storage_delete(op_path, recursive);
    file_op = file_id ? FILE_OP_DELETE : FILE_OP_NONE;
    status_about_locked("Deleting", base_name(op_path));
}

static void text_done_locked(void) {
    const dt_dialog_t* d = &state.dialog;
    if(file_op != FILE_OP_NONE) return; /* an answer is on its way */
    const char* problem = NULL;
    const size_t n = strlen(d->text);
    if(n == 0 || d->text[0] == ' ' || d->text[n - 1] == ' ' || d->text[n - 1] == '.')
        problem = "That name won't do";
    else if(strpbrk(d->text, "\\/:*?\"<>|"))
        problem = "No \\ / : * ? \" < > | in a name";
    else if(!join_path(op_new_path, state.cwd, d->text))
        problem = "That name is too long";
    if(problem) {
        status_locked(problem);
        return;
    }
    if(d->action == ACT_NEW_FOLDER) {
        file_op = FILE_OP_MKDIR;
        file_id = desktop_link_storage_mkdir(op_new_path);
    } else if(strcmp(op_path, op_new_path) == 0) {
        state.dialog.kind = DT_DIALOG_NONE;
        return;
    } else if(strcasecmp(op_path, op_new_path) == 0) {
        file_op = FILE_OP_RENAME; /* only the case changes: the same file */
        file_id = desktop_link_storage_rename(op_path, op_new_path);
    } else {
        file_op = FILE_OP_CHECK_NAME;
        file_id = desktop_link_storage_stat(op_new_path);
    }
    if(!file_id) file_op = FILE_OP_NONE;
}

static void do_action_locked(uint8_t action) {
    state.dialog.kind = DT_DIALOG_NONE;
    switch(action) {
    case ACT_OPEN:
        activate_file_locked();
        break;
    case ACT_RENAME:
        text_begin_locked("Rename to", base_name(op_path), ACT_RENAME);
        break;
    case ACT_NEW_FOLDER:
        text_begin_locked("New folder", "", ACT_NEW_FOLDER);
        break;
    case ACT_DELETE:
        menu_begin_locked(op_is_dir ? "Delete this folder?" : "Delete this file?", base_name(op_path));
        menu_add_locked("Cancel", ACT_CANCEL);
        menu_add_locked("Delete", ACT_DELETE_YES);
        break;
    case ACT_DELETE_YES:
        delete_locked(false);
        break;
    case ACT_DELETE_ALL_YES:
        delete_locked(true);
        break;
    case ACT_PIN:
        pin_menu_locked();
        break;
    case ACT_RESET_YES:
        dt_config_default(&state.config);
        reload_dir_locked();
        notify(COLOURS_CHANGED);
        break;
    default:
        if(action >= ACT_PIN_AT) pin_locked(action - ACT_PIN_AT, op_path);
        break;
    }
}

static void dialog_text_locked(const char* text) {
    dt_dialog_t* d = &state.dialog;
    if(d->kind != DT_DIALOG_TEXT) return;
    for(; *text; text++) {
        const size_t n = strlen(d->text);
        if(n + 1 >= sizeof(d->text)) return;
        memmove(d->text + d->cursor + 1, d->text + d->cursor, n + 1 - (size_t)d->cursor);
        d->text[d->cursor++] = *text;
    }
}

static void dialog_key_locked(uint8_t key) {
    dt_dialog_t* d = &state.dialog;
    if(key == USB_DISPLAY_KEY_ESC) {
        d->kind = DT_DIALOG_NONE;
        return;
    }
    if(d->kind == DT_DIALOG_TEXT) {
        const int n = (int)strlen(d->text);
        if(key == USB_DISPLAY_KEY_ENTER) text_done_locked();
        else if(key == USB_DISPLAY_KEY_LEFT && d->cursor > 0) d->cursor--;
        else if(key == USB_DISPLAY_KEY_RIGHT && d->cursor < n) d->cursor++;
        else if(key == USB_DISPLAY_KEY_UP) d->cursor = 0;
        else if(key == USB_DISPLAY_KEY_DOWN) d->cursor = n;
        else if(key == USB_DISPLAY_KEY_BACKSPACE && d->cursor > 0) {
            memmove(d->text + d->cursor - 1, d->text + d->cursor, (size_t)(n + 1 - d->cursor));
            d->cursor--;
        }
        return;
    }
    if(key == USB_DISPLAY_KEY_ENTER) do_action_locked(d->item[d->sel].action);
    else if(key == USB_DISPLAY_KEY_UP) d->sel = (d->sel + d->count - 1) % d->count;
    else if(key == USB_DISPLAY_KEY_DOWN) d->sel = (d->sel + 1) % d->count;
    else if(key == USB_DISPLAY_KEY_BACKSPACE) d->kind = DT_DIALOG_NONE;
}

/* ---- settings ---- */

static void close_settings_locked(void) {
    state.settings_open = false;
    save_config_locked();
}

static void change_dock_locked(int slot, int step) {
    char* entry = state.config.dock[slot];
    int count = 0, at = -1;
    for(; desktop_app(count); count++)
        if(strcmp(desktop_app(count), entry) == 0) at = count;
    /* After the last app comes "empty". A pinned file is before the first. */
    if(at < 0) at = entry[0] ? (step > 0 ? -1 : count + 1) : count;
    at = (at + step + count + 1) % (count + 1);
    strcpy(entry, at < count ? desktop_app(at) : "");
}

static void change_setting_locked(int step) {
    dt_config_t* c = &state.config;
    switch(state.setting_sel) {
    case DT_SET_COLOURS:
        c->colours = (uint8_t)((c->colours + DT_COLOURS_COUNT + step) % DT_COLOURS_COUNT);
        notify(COLOURS_CHANGED);
        break;
    case DT_SET_CLOCK: c->clock_12h = !c->clock_12h; break;
    case DT_SET_START:
        c->start = (uint8_t)((c->start + DT_START_COUNT + step) % DT_START_COUNT);
        break;
    case DT_SET_HIDDEN:
        c->show_hidden = !c->show_hidden;
        reload_dir_locked();
        break;
    case DT_SET_MOUSE: c->mouse = !c->mouse; break;
    case DT_SET_RESET:
        menu_begin_locked("Reset these settings?", "");
        menu_add_locked("Cancel", ACT_CANCEL);
        menu_add_locked("Reset", ACT_RESET_YES);
        break;
    default: change_dock_locked(state.setting_sel - DT_SET_DOCK, step); break;
    }
}

static void settings_key_locked(uint8_t key) {
    if(key == USB_DISPLAY_KEY_ESC || key == USB_DISPLAY_KEY_BACKSPACE) close_settings_locked();
    else if(key == USB_DISPLAY_KEY_UP) state.setting_sel += DT_SET_COUNT - 1;
    else if(key == USB_DISPLAY_KEY_DOWN) state.setting_sel++;
    else if(key == USB_DISPLAY_KEY_LEFT) change_setting_locked(-1);
    else if(key == USB_DISPLAY_KEY_RIGHT || key == USB_DISPLAY_KEY_ENTER) change_setting_locked(1);
    state.setting_sel %= DT_SET_COUNT;
}

/* ---- keyboard and mouse ---- */

static void files_key_locked(uint8_t key, bool long_press) {
    const int rows = desktop_files_rows(&state), page = desktop_files_visible(&state);
    find[0] = 0;
    switch(key) {
    case USB_DISPLAY_KEY_UP:
        state.file_sel = state.file_sel > 0 ? state.file_sel - 1 : rows - 1;
        break;
    case USB_DISPLAY_KEY_DOWN:
        state.file_sel = state.file_sel < rows - 1 ? state.file_sel + 1 : 0;
        break;
    case USB_DISPLAY_KEY_LEFT:
        state.file_sel -= page;
        break;
    case USB_DISPLAY_KEY_RIGHT:
        state.file_sel += page;
        break;
    case USB_DISPLAY_KEY_ENTER:
        if(long_press) file_menu_locked();
        else activate_file_locked();
        return;
    case USB_DISPLAY_KEY_ESC:
        if(state.files_large) {
            state.files_large = false;
            break;
        }
        /* fall through */
    case USB_DISPLAY_KEY_BACKSPACE:
        open_parent_locked();
        return;
    default:
        return;
    }
    load_around_locked();
}

static void set_focus_locked(dt_focus_t focus) {
    state.focus = focus;
    typing = false;
    load_around_locked(); /* the list may have become larger or smaller */
}

static void handle_key_locked(uint8_t key, bool long_press) {
    if(state.locked) {
        flipper_key_locked(key, long_press);
        return;
    }
    if(view) {
        const bool used = view->key && view->key(key, long_press);
        if(!used && key == USB_DISPLAY_KEY_ESC) desktop_view_close();
        return;
    }
    state.status[0] = 0;
    if(state.dialog.kind != DT_DIALOG_NONE) {
        dialog_key_locked(key);
    } else if(state.settings_open) {
        settings_key_locked(key);
    } else if(key == USB_DISPLAY_KEY_TAB) {
        set_focus_locked((state.focus + 1) % DT_FOCUS_COUNT);
    } else if(key == USB_DISPLAY_KEY_SHIFT_TAB) {
        set_focus_locked((state.focus + DT_FOCUS_COUNT - 1) % DT_FOCUS_COUNT);
    } else if(state.focus == DT_FOCUS_FILES) {
        files_key_locked(key, long_press);
    } else if(state.focus == DT_FOCUS_DOCK) {
        if(key == USB_DISPLAY_KEY_UP) state.dock_sel += DOCK_TILES - 1;
        else if(key == USB_DISPLAY_KEY_DOWN) state.dock_sel++;
        else if(key == USB_DISPLAY_KEY_ENTER) activate_dock_locked();
        state.dock_sel %= DOCK_TILES;
    } else {
        flipper_key_locked(key, long_press);
    }
}

static void handle_text_locked(const char* text) {
    if(!state.locked && view) {
        if(view->text) view->text(text);
        return;
    }
    state.status[0] = 0;
    if(desktop_is_mirror(&state)) {
        flipper_text_locked(text);
    } else if(state.dialog.kind != DT_DIALOG_NONE) {
        dialog_text_locked(text);
    } else if(state.settings_open) {
        return;
    } else if(state.focus == DT_FOCUS_FLIPPER) {
        flipper_text_locked(text);
    } else if(state.focus == DT_FOCUS_FILES) {
        const bool finding =
            find[0] && xTaskGetTickCount() - find_at <= pdMS_TO_TICKS(FIND_PAUSE_MS);
        if(text[0] == ' ' && !finding) {
            state.files_large = !state.files_large;
            load_around_locked();
        } else {
            find_file_locked(text);
        }
    }
}

static bool inside(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && y >= ry && x < rx + rw && y < ry + rh;
}

/* A click selects; a click on what is selected opens it. */
static void click_files_locked(int x, int y, uint8_t button) {
    const bool was = state.focus == DT_FOCUS_FILES;
    const int row = desktop_hit_file(&state, x, y);
    if(!was) set_focus_locked(DT_FOCUS_FILES);
    find[0] = 0;
    if(button == 2) {
        if(row >= 0) state.file_sel = row;
        file_menu_locked();
    } else if(row >= 0 && was && row == state.file_sel) {
        activate_file_locked();
    } else if(row >= 0) {
        state.file_sel = row;
    } else if(was && y < desktop_files_y(&state) + TITLE_H) {
        state.files_large = !state.files_large;
        load_around_locked();
    }
}

static void click_settings_locked(int x, int y, uint8_t button) {
    const int row = desktop_hit_setting(x, y);
    if(row >= 0 && row == state.setting_sel)
        change_setting_locked(button == 2 || (x < FILES_X + FILES_W - 60 && x > 160) ? -1 : 1);
    else if(row >= 0)
        state.setting_sel = row;
    else if(!inside(x, y, FILES_X, PAGE_Y + TITLE_H, FILES_W, PAGE_H - TITLE_H))
        close_settings_locked();
}

static void handle_click_locked(int x, int y, uint8_t button) {
    if(!state.locked && view) {
        if(view->click) view->click(x, y, button);
        return;
    }
    if(desktop_is_mirror(&state)) {
        if(state.config.mouse) flipper_click_locked(button);
        return;
    }
    state.status[0] = 0;
    if(state.dialog.kind != DT_DIALOG_NONE) {
        const int item = desktop_hit_dialog(&state.dialog, x, y);
        if(item >= 0) do_action_locked(state.dialog.item[item].action);
        else if(item == -2) state.dialog.kind = DT_DIALOG_NONE;
    } else if(state.settings_open) {
        click_settings_locked(x, y, button);
    } else if(
        (state.files_large && state.focus == DT_FOCUS_FILES && y >= PAGE_Y) ||
        inside(x, y, FILES_X, FLIP_Y + FLIP_H + 4, FILES_W, HINT_Y - (FLIP_Y + FLIP_H + 4))) {
        click_files_locked(x, y, button);
    } else if(inside(x, y, DOCK_X, DOCK_Y, DOCK_W, DOCK_H)) {
        const int tile = desktop_hit_dock(x, y);
        const bool was = state.focus == DT_FOCUS_DOCK;
        set_focus_locked(DT_FOCUS_DOCK);
        if(tile < 0) return;
        if(was && tile == state.dock_sel) activate_dock_locked();
        else state.dock_sel = tile;
    } else if(inside(x, y, FLIP_X, FLIP_Y, FLIP_W, FLIP_H)) {
        if(state.focus != DT_FOCUS_FLIPPER) set_focus_locked(DT_FOCUS_FLIPPER);
        else if(y < FLIP_Y + TITLE_H) set_focus_locked(DT_FOCUS_MIRROR);
        else if(state.config.mouse) flipper_click_locked(button);
    }
}

static void handle_wheel_locked(int delta) {
    if(!state.locked && view) {
        if(view->wheel) view->wheel(delta);
        return;
    }
    const int step = delta < 0 ? -1 : 1;
    if(desktop_is_mirror(&state) ||
       (state.focus == DT_FOCUS_FLIPPER && state.dialog.kind == DT_DIALOG_NONE &&
        !state.settings_open)) {
        if(state.config.mouse) flipper_wheel_locked(delta);
    } else if(state.dialog.kind == DT_DIALOG_MENU) {
        dt_dialog_t* d = &state.dialog;
        d->sel = (d->sel + d->count + step) % d->count;
    } else if(state.dialog.kind != DT_DIALOG_NONE) {
        return;
    } else if(state.settings_open) {
        state.setting_sel = (state.setting_sel + DT_SET_COUNT + step) % DT_SET_COUNT;
    } else if(state.focus == DT_FOCUS_DOCK) {
        state.dock_sel = (state.dock_sel + DOCK_TILES + step) % DOCK_TILES;
    } else {
        /* The list moves under the selection, which stays on the screen. */
        const int visible = desktop_files_visible(&state);
        const int most = desktop_files_rows(&state) - visible;
        find[0] = 0;
        state.file_scroll += delta;
        if(state.file_scroll > most) state.file_scroll = most;
        if(state.file_scroll < 0) state.file_scroll = 0;
        if(state.file_sel < state.file_scroll) state.file_sel = state.file_scroll;
        if(state.file_sel >= state.file_scroll + visible)
            state.file_sel = state.file_scroll + visible - 1;
        load_around_locked();
    }
}

static void handle_inputs_locked(void) {
    desktop_input_t in;
    while(xQueueReceive(input_queue, &in, 0) == pdTRUE) {
        switch(in.type) {
        case DESKTOP_INPUT_KEY: handle_key_locked(in.key, in.long_press); break;
        case DESKTOP_INPUT_TEXT: handle_text_locked(in.text); break;
        case DESKTOP_INPUT_CLICK: handle_click_locked(in.x, in.y, in.button); break;
        case DESKTOP_INPUT_WHEEL: handle_wheel_locked(in.delta); break;
        }
    }
}

void desktop_task_post_input(const desktop_input_t* input) {
    if(!input_queue) return;
    if(xQueueSend(input_queue, input, 0) == pdTRUE) notify(INPUT_PENDING);
}

void desktop_task_set_remote(bool connected) {
    if(!lock) return;
    take();
    state.input_ready = connected;
    if(state.config.start == DT_START_AUTO) apply_start_locked();
    give();
    notify(DIRTY_FULL);
}

/* ---- views ---- */

void desktop_view_open(const desktop_view_t* wanted) {
    view_wanted = wanted;
    notify(VIEW_CHANGED);
}

void desktop_view_close(void) {
    desktop_view_open(NULL);
}

void desktop_view_redraw(void) {
    notify(DIRTY_FULL);
}

/* ---- the task ---- */

/* Asks again for what changes by itself. *last: 0 for never. */
static bool due(TickType_t* last, TickType_t now, uint32_t period_ms) {
    if(*last && now - *last < pdMS_TO_TICKS(period_ms)) return false;
    *last = now ? now : 1;
    return true;
}

static void poll_locked(TickType_t now, bool everything) {
    static TickType_t last_clock, last_sd, last_power;
    if(everything) {
        last_clock = last_sd = last_power = 0;
        if(!config_loaded && !config_read_id)
            config_read_id = desktop_link_storage_read(DT_CONFIG_PATH);
        if(!list_id) open_dir_locked(state.cwd, NULL);
    }
    if(due(&last_clock, now, CLOCK_POLL_MS))
        desktop_link_simple(PB_Main_system_get_datetime_request_tag);
    if(due(&last_sd, now, SD_POLL_MS) && !info_id) info_id = desktop_link_storage_info("/ext");
    if(due(&last_power, now, POWER_POLL_MS))
        desktop_link_simple(PB_Main_system_power_info_request_tag);
}

static void render_locked(uint32_t bits) {
    if(view && !state.locked) {
        gfx_reset_clip();
        if(bits != DIRTY_FLIPPER) view->render();
    } else if(bits == DIRTY_FLIPPER) {
        desktop_render_flipper(&state);
    } else {
        desktop_render(&state);
    }
}

static void desktop_task(void* arg) {
    (void)arg;
    uint32_t bits = DIRTY_FULL;
    while(true) {
        const TickType_t now = xTaskGetTickCount();
        const desktop_view_t* closed = NULL;
        take();
        if(bits & INPUT_PENDING) handle_inputs_locked();
        if(view != view_wanted) {
            closed = view;
            view = view_wanted;
            bits |= VIEW_CHANGED;
        }
        const bool asks = state.link_up && !state.locked && !locked_id;
        if(asks) poll_locked(now, bits & SESSION_STARTED);
        const bool moving = has_rainbow_locked();
        if(moving || (bits & COLOURS_CHANGED)) apply_colours_locked(now);
        bits &= ~COLOURS_CHANGED;
        if(view && view->refresh_ms) bits |= DIRTY_FULL;
        if(bits) render_locked(bits);
        const uint32_t wait = view && view->refresh_ms ? view->refresh_ms :
                              moving                    ? RAINBOW_STEP_MS :
                                                          1000;
        give();
        if(closed && closed->closed) closed->closed();

        bits = 0;
        xTaskNotifyWait(0, UINT32_MAX, &bits, pdMS_TO_TICKS(wait));
    }
}

void desktop_task_init(void) {
    desktop_state_init(&state);
    state.focus = DT_FOCUS_MIRROR; /* until a computer connects, see DT_START_AUTO */
    bitmap_xbm_to_screen_frame(
        state.frame, bitmap_default_screen, FLIPPER_SCREEN_WIDTH, FLIPPER_SCREEN_HEIGHT);
    apply_colours_locked(0);
    desktop_render(&state);

    input_queue = xQueueCreate(INPUT_QUEUE_LEN, sizeof(desktop_input_t));
    configASSERT(input_queue);
    lock = xSemaphoreCreateMutex();
    configASSERT(lock);
    static const LinkListener listener = {
        .on_state = on_link_state,
        .on_message = on_link_message,
        .on_picture = on_link_picture,
    };
    uart_link_set_listener(&listener);
    BaseType_t ok =
        xTaskCreate(desktop_task, "desktop", DESKTOP_TASK_STACK_WORDS, NULL, 1, &task);
    configASSERT(ok == pdPASS);
    (void)ok;
}
