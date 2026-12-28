// The bus hardware that coproc_bus.c drives: an I2C memory at address 0x50 on
// either bus (one address byte, 256 bytes), an SPI device that answers each
// byte with its complement, and a UART whose bytes go to and come from the
// test (`serial HEX`).
#include "bus_hw.h"
#include "sim_hw.h"

#include <stdio.h>
#include <string.h>

void sim_say(const char* text);

void bus_hw_pin_reset(uint8_t pin) {
    gpio_init(pin);
}

uint8_t bus_hw_pwm_set(uint8_t pin, uint32_t hz, uint16_t duty, uint32_t* actual_hz) {
    if(pin == 24 || pin == 25) return COPROC_BUS_STATUS_BAD_PIN;
    char line[48];
    snprintf(line, sizeof(line), "pwm %u %u %u\n", pin, hz, duty);
    sim_say(line);
    *actual_hz = hz + 1;
    return COPROC_BUS_STATUS_OK;
}

void bus_hw_pwm_stop(uint8_t pin) {
    char line[32];
    snprintf(line, sizeof(line), "pwm %u off\n", pin);
    sim_say(line);
}

static uint8_t memory[2][256];
static uint8_t memory_at[2];

uint8_t bus_hw_i2c_open(uint8_t bus, uint8_t sda, uint8_t scl, uint32_t hz, uint32_t* actual_hz) {
    (void)bus;
    (void)sda;
    (void)scl;
    *actual_hz = hz;
    return COPROC_BUS_STATUS_OK;
}

void bus_hw_i2c_close(uint8_t bus) {
    sim_say(bus ? "i2c 1 closed\n" : "i2c 0 closed\n");
}

uint8_t bus_hw_i2c_transfer(
    uint8_t bus,
    uint8_t address,
    const uint8_t* out,
    size_t out_size,
    uint8_t* in,
    size_t in_size,
    uint32_t timeout_us) {
    (void)timeout_us;
    if(address != 0x50) return COPROC_BUS_STATUS_NO_ACK;
    if(out_size) memory_at[bus] = out[0];
    for(size_t i = 1; i < out_size; i++) memory[bus][memory_at[bus]++] = out[i];
    for(size_t i = 0; i < in_size; i++) in[i] = memory[bus][memory_at[bus]++];
    return COPROC_BUS_STATUS_OK;
}

uint8_t bus_hw_spi_open(const BusSpi* spi, uint32_t* actual_hz) {
    *actual_hz = spi->hz;
    return COPROC_BUS_STATUS_OK;
}

void bus_hw_spi_close(void) {
    sim_say("spi closed\n");
}

void bus_hw_spi_select(bool selected) {
    sim_say(selected ? "cs 0\n" : "cs 1\n");
}

void bus_hw_spi_transfer(const uint8_t* out, uint8_t* in, size_t size) {
    for(size_t i = 0; in && i < size; i++) in[i] = (uint8_t)~(out ? out[i] : 0);
}

static bool uart_open;
static uint8_t uart_waiting[4096];
static size_t uart_size;

uint8_t bus_hw_uart_open(uint8_t tx, uint8_t rx, uint32_t baud, uint32_t* actual_baud) {
    (void)tx;
    if(baud < 500) return COPROC_BUS_STATUS_BAD_ARG;
    uart_open = rx != BUS_PIN_NONE;
    uart_size = 0;
    *actual_baud = baud;
    return COPROC_BUS_STATUS_OK;
}

void bus_hw_uart_close(void) {
    uart_open = false;
    sim_say("uart closed\n");
}

size_t bus_hw_uart_write(const uint8_t* data, size_t size, uint32_t timeout_us) {
    (void)timeout_us;
    if(size > 100) size = 100; // slow
    char line[2 * 100 + 8] = "uart ";
    for(size_t i = 0; i < size; i++) sprintf(line + 5 + 2 * i, "%02x", data[i]);
    strcat(line, "\n");
    sim_say(line);
    return size;
}

void sim_bus_serial(const char* hex) {
    unsigned byte;
    while(uart_open && sscanf(hex, "%2x", &byte) == 1) {
        uart_waiting[uart_size++] = (uint8_t)byte;
        hex += 2;
    }
}

size_t bus_hw_uart_read(uint8_t* out, size_t out_cap, bool* lost) {
    if(!out) return uart_size != 0;
    *lost = false;
    const size_t size = uart_size < out_cap ? uart_size : out_cap;
    memcpy(out, uart_waiting, size);
    uart_size = 0;
    return size;
}
