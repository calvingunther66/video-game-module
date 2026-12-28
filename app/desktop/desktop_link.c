#include "desktop_link.h"

#include <pb_decode.h>
#include <stdlib.h>
#include <string.h>

#include "uart.h"

static PB_Main* request(pb_size_t which_content) {
    PB_Main* message = calloc(1, sizeof(PB_Main));
    if(message) message->which_content = which_content;
    return message;
}

/* complete = false: a field didn't fit in memory. */
static uint32_t submit(PB_Main* message, bool complete) {
    if(!complete) {
        pb_release(&PB_Main_msg, message);
        free(message);
        return 0;
    }
    return uart_link_send(message);
}

static bool set_text(char** field, const char* text) {
    *field = strdup(text);
    return *field != NULL;
}

uint32_t desktop_link_simple(uint16_t which_content) {
    return uart_link_send(request(which_content));
}

uint32_t desktop_link_input(uint8_t key, uint8_t type) {
    PB_Main* m = request(PB_Main_gui_send_input_event_request_tag);
    if(!m) return 0;
    m->content.gui_send_input_event_request.key = (PB_Gui_InputKey)key;
    m->content.gui_send_input_event_request.type = (PB_Gui_InputType)type;
    return uart_link_send(m);
}

uint32_t desktop_link_ascii(uint8_t value) {
    PB_Main* m = request(PB_Main_gui_send_ascii_event_request_tag);
    if(!m) return 0;
    m->content.gui_send_ascii_event_request.value = value;
    return uart_link_send(m);
}

uint32_t desktop_link_app_start(const char* app, const char* args) {
    PB_Main* m = request(PB_Main_app_start_request_tag);
    if(!m) return 0;
    PB_App_StartRequest* start = &m->content.app_start_request;
    return submit(m, set_text(&start->name, app) && set_text(&start->args, args));
}

uint32_t desktop_link_storage_info(const char* path) {
    PB_Main* m = request(PB_Main_storage_info_request_tag);
    return m ? submit(m, set_text(&m->content.storage_info_request.path, path)) : 0;
}

uint32_t desktop_link_storage_list(const char* path) {
    PB_Main* m = request(PB_Main_storage_list_request_tag);
    return m ? submit(m, set_text(&m->content.storage_list_request.path, path)) : 0;
}

uint32_t desktop_link_storage_stat(const char* path) {
    PB_Main* m = request(PB_Main_storage_stat_request_tag);
    return m ? submit(m, set_text(&m->content.storage_stat_request.path, path)) : 0;
}

uint32_t desktop_link_storage_read(const char* path) {
    PB_Main* m = request(PB_Main_storage_read_request_tag);
    return m ? submit(m, set_text(&m->content.storage_read_request.path, path)) : 0;
}

uint32_t desktop_link_storage_write(const char* path, const void* data, size_t size) {
    PB_Main* m = request(PB_Main_storage_write_request_tag);
    if(!m) return 0;
    PB_Storage_WriteRequest* write = &m->content.storage_write_request;
    write->has_file = true;
    write->file.data = malloc(PB_BYTES_ARRAY_T_ALLOCSIZE(size));
    if(write->file.data) {
        write->file.data->size = (pb_size_t)size;
        memcpy(write->file.data->bytes, data, size);
    }
    return submit(m, write->file.data && set_text(&write->path, path));
}

uint32_t desktop_link_storage_mkdir(const char* path) {
    PB_Main* m = request(PB_Main_storage_mkdir_request_tag);
    return m ? submit(m, set_text(&m->content.storage_mkdir_request.path, path)) : 0;
}

uint32_t desktop_link_storage_rename(const char* from, const char* to) {
    PB_Main* m = request(PB_Main_storage_rename_request_tag);
    if(!m) return 0;
    PB_Storage_RenameRequest* rename = &m->content.storage_rename_request;
    return submit(m, set_text(&rename->old_path, from) && set_text(&rename->new_path, to));
}

uint32_t desktop_link_storage_delete(const char* path, bool recursive) {
    PB_Main* m = request(PB_Main_storage_delete_request_tag);
    if(!m) return 0;
    m->content.storage_delete_request.recursive = recursive;
    return submit(m, set_text(&m->content.storage_delete_request.path, path));
}
