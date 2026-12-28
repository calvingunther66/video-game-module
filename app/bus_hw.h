#pragma once
/*
 * The hardware behind the bus expander (coproc_bus.c): PWM and I2C blocks, and
 * SPI and UART made with PIO, so that those work on any breakout pin. Pins are
 * checked and kept apart by the caller. Everything runs on compute_task but
 * bus_hw_uart_read(), which uart_task calls.
 *
 * bus_hw_rp2040.c is the real one; tests/host/sim has one for the PC.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "coproc_bus.h"

#define BUS_PIN_NONE 0xFF

// All of these return a COPROC_BUS_STATUS_*.

uint8_t bus_hw_pwm_set(uint8_t pin, uint32_t hz, uint16_t duty, uint32_t* actual_hz);
void bus_hw_pwm_stop(uint8_t pin);

// `bus` is 0 or 1, see coproc_bus_i2c_of().
uint8_t bus_hw_i2c_open(uint8_t bus, uint8_t sda, uint8_t scl, uint32_t hz, uint32_t* actual_hz);
void bus_hw_i2c_close(uint8_t bus);
// Writes, then reads with a repeated start. Either part may be empty, not both.
uint8_t bus_hw_i2c_transfer(
    uint8_t bus,
    uint8_t address,
    const uint8_t* out,
    size_t out_size,
    uint8_t* in,
    size_t in_size,
    uint32_t timeout_us);

typedef struct {
    uint8_t sck;
    uint8_t mosi; // or BUS_PIN_NONE
    uint8_t miso; // or BUS_PIN_NONE
    uint8_t cs; // or BUS_PIN_NONE
    uint8_t mode; // 0 to 3
    uint32_t hz;
} BusSpi;

uint8_t bus_hw_spi_open(const BusSpi* spi, uint32_t* actual_hz);
void bus_hw_spi_close(void);
void bus_hw_spi_select(bool selected);
// `out` NULL: sends zeros. `in` NULL: drops what comes back.
void bus_hw_spi_transfer(const uint8_t* out, uint8_t* in, size_t size);

// 8N1. `tx` or `rx` may be BUS_PIN_NONE.
uint8_t bus_hw_uart_open(uint8_t tx, uint8_t rx, uint32_t baud, uint32_t* actual_baud);
void bus_hw_uart_close(void);
// Waits for room, but not for longer than timeout_us. Returns the bytes taken.
size_t bus_hw_uart_write(const uint8_t* data, size_t size, uint32_t timeout_us);
// What has come in since the last call. `lost`: there was more. With `out`
// NULL it returns 1 if there is something and 0 if not.
size_t bus_hw_uart_read(uint8_t* out, size_t out_cap, bool* lost);

// Makes the pin an input without pulls.
void bus_hw_pin_reset(uint8_t pin);
