#pragma once
/*
 * The part of the Pico SDK that the link and coprocessor code uses, backed by
 * sim.c. Pins are wires that a test can drive: see sim.c for the commands.
 */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef unsigned int uint;
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#define __not_in_flash_func(name) name
#define __time_critical_func(name) name

uint32_t time_us_32(void);
uint32_t save_and_disable_interrupts(void);
void restore_interrupts(uint32_t status);

// UART0: the link
typedef struct uart_inst uart_inst_t;
#define uart0 ((uart_inst_t*)0)
#define UART0_IRQ 20
#define UART_PARITY_NONE 0
#define uart_init(uart, baud) uart_set_baudrate(uart, baud)
void uart_set_baudrate(uart_inst_t* uart, uint baud);
bool uart_is_readable(uart_inst_t* uart);
char uart_getc(uart_inst_t* uart);
void uart_putc_raw(uart_inst_t* uart, char c);
void uart_write_blocking(uart_inst_t* uart, const uint8_t* data, size_t size);
#define uart_set_fifo_enabled(...) ((void)0)
#define uart_set_format(...)       ((void)0)
#define uart_set_hw_flow(...)      ((void)0)
#define uart_set_irq_enables(...)  ((void)0)
#define irq_set_enabled(...)       ((void)0)
void irq_set_exclusive_handler(uint num, void (*handler)(void));

// GPIO
enum { GPIO_FUNC_XIP = 0, GPIO_FUNC_SPI = 1, GPIO_FUNC_UART = 2, GPIO_FUNC_I2C = 3,
       GPIO_FUNC_PWM = 4, GPIO_FUNC_SIO = 5, GPIO_FUNC_PIO0 = 6, GPIO_FUNC_PIO1 = 7,
       GPIO_FUNC_NULL = 0x1f };
#define GPIO_IN  false
#define GPIO_OUT true
#define GPIO_IRQ_EDGE_FALL 4u
#define GPIO_IRQ_EDGE_RISE 8u
void gpio_init(uint pin);
void gpio_set_function(uint pin, uint fn);
uint gpio_get_function(uint pin);
void gpio_set_dir(uint pin, bool out);
bool gpio_is_dir_out(uint pin);
void gpio_put(uint pin, bool level);
bool gpio_get(uint pin);
void gpio_set_pulls(uint pin, bool up, bool down);
#define gpio_pull_up(pin)       gpio_set_pulls(pin, true, false)
#define gpio_pull_down(pin)     gpio_set_pulls(pin, false, true)
#define gpio_disable_pulls(pin) gpio_set_pulls(pin, false, false)
#define gpio_set_input_enabled(...) ((void)0)
typedef void (*gpio_irq_callback_t)(uint gpio, uint32_t events);
void gpio_set_irq_enabled(uint pin, uint32_t events, bool enabled);
void gpio_set_irq_enabled_with_callback(
    uint pin, uint32_t events, bool enabled, gpio_irq_callback_t callback);

// ADC
#define adc_init() ((void)0)
#define adc_gpio_init(pin) gpio_set_function(pin, GPIO_FUNC_NULL)
void adc_select_input(uint input);
uint16_t adc_read(void);
