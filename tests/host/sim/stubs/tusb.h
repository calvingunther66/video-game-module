#pragma once
// What usb_display.c uses of TinyUSB; sim_usb.c connects it to a socket.
#include <stdbool.h>
#include <stdint.h>
bool tud_cdc_n_connected(uint8_t port);
uint32_t tud_cdc_n_available(uint8_t port);
uint32_t tud_cdc_n_read(uint8_t port, void* data, uint32_t size);
uint32_t tud_cdc_n_write_available(uint8_t port);
uint32_t tud_cdc_n_write(uint8_t port, const void* data, uint32_t size);
uint32_t tud_cdc_n_write_flush(uint8_t port);
