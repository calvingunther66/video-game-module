#pragma once
/*
 * The requests that the desktop sends to the Flipper. Each returns the
 * command ID of the answer, 0 if the request couldn't be sent.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* For the requests without arguments: which_content of PB_Main. */
uint32_t desktop_link_simple(uint16_t which_content);

uint32_t desktop_link_input(uint8_t key, uint8_t type); /* PB_Gui_InputKey, PB_Gui_InputType */
uint32_t desktop_link_ascii(uint8_t value); /* Flipware only */
uint32_t desktop_link_app_start(const char* app, const char* args);

uint32_t desktop_link_storage_info(const char* path);
uint32_t desktop_link_storage_list(const char* path);
uint32_t desktop_link_storage_stat(const char* path);
uint32_t desktop_link_storage_read(const char* path);
uint32_t desktop_link_storage_write(const char* path, const void* data, size_t size);
uint32_t desktop_link_storage_mkdir(const char* path);
uint32_t desktop_link_storage_rename(const char* from, const char* to);
uint32_t desktop_link_storage_delete(const char* path, bool recursive);
