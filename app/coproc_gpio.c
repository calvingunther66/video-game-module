#include "coproc_gpio.h"
#include "coproc.h"
#include "coproc_bus.h"
#include "led.h"
#include "bench/bench.h"

#include <hardware/adc.h>
#include <hardware/gpio.h>
#include <pico/stdlib.h>
#include <FreeRTOS.h>
#include <task.h>

#define COPROC_GPIO_ADC_FIRST_PIN 26
#define COPROC_GPIO_ADC_LAST_PIN  29

// Breakout pins only (X7: GPIO 16, 17, 21-29). This is the one place that
// decides what the Flipper may touch, so the link UART (0/1) and the PicoDVI
// pins (8-15) can never be reconfigured from the other end.
bool coproc_gpio_pin_allowed(uint8_t pin) {
    return pin == 16 || pin == 17 || (pin >= 21 && pin <= 29);
}

void coproc_gpio_claim(uint8_t pin) {
    led_release_pin(pin);
}

// Edges ---------------------------------------------------------------------

// Filled by the GPIO interrupt, emptied by uart_task. A full ring drops new
// edges and says so with one "lost" record.
#define EDGE_RING_SIZE 128 // a power of two

typedef struct {
    uint32_t time_us;
    uint8_t pin;
    uint8_t level;
} Edge;

static Edge edge_ring[EDGE_RING_SIZE];
static volatile uint16_t edge_head, edge_tail;
static volatile bool edge_lost;

static void edge_irq(uint gpio, uint32_t events) {
    if(!coproc_event_wanted(COPROC_TASK_GPIO)) return;
    const uint32_t now = time_us_32();
    // Both edges since the last interrupt: a pulse. It ended at the level the
    // pin has now, so the other edge came first.
    const bool level = gpio_get(gpio);
    const uint32_t first = level ? GPIO_IRQ_EDGE_FALL : GPIO_IRQ_EDGE_RISE;
    const uint32_t order[2] = {first, first ^ (GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE)};
    for(int i = 0; i < 2; i++) {
        if(!(events & order[i])) continue;
        const uint16_t next = (edge_head + 1) % EDGE_RING_SIZE;
        if(next == edge_tail) {
            edge_lost = true;
            return;
        }
        edge_ring[edge_head] = (Edge){
            .time_us = now,
            .pin = (uint8_t)gpio,
            .level = order[i] == GPIO_IRQ_EDGE_RISE,
        };
        edge_head = next;
    }
}

static uint8_t* edge_put(uint8_t* out, uint8_t pin, uint8_t level, uint32_t time_us) {
    out[0] = pin;
    out[1] = level;
    for(int i = 0; i < 4; i++) out[2 + i] = (uint8_t)(time_us >> (8 * i));
    return out + COPROC_GPIO_EDGE_RECORD_SIZE;
}

static size_t edge_source(uint8_t* out, size_t out_cap) {
    if(!out) return edge_head != edge_tail || edge_lost;

    uint8_t* at = out;
    while(edge_tail != edge_head &&
          (size_t)(at - out) + 2 * COPROC_GPIO_EDGE_RECORD_SIZE <= out_cap) {
        const Edge edge = edge_ring[edge_tail];
        edge_tail = (edge_tail + 1) % EDGE_RING_SIZE;
        at = edge_put(at, edge.pin, edge.level, edge.time_us);
    }
    if(edge_tail == edge_head && edge_lost) {
        edge_lost = false;
        at = edge_put(at, COPROC_GPIO_EDGE_LOST, 0, time_us_32());
    }
    return (size_t)(at - out);
}

static uint8_t coproc_gpio_set_edge(uint8_t pin, uint8_t edges) {
    if(edges > (COPROC_GPIO_EDGE_RISE | COPROC_GPIO_EDGE_FALL)) return COPROC_GPIO_STATUS_BAD_ARG;
    uint32_t events = 0;
    if(edges & COPROC_GPIO_EDGE_RISE) events |= GPIO_IRQ_EDGE_RISE;
    if(edges & COPROC_GPIO_EDGE_FALL) events |= GPIO_IRQ_EDGE_FALL;
    gpio_set_irq_enabled(pin, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, false);
    if(events) gpio_set_irq_enabled(pin, events, true);
    return COPROC_GPIO_STATUS_OK;
}

static bool coproc_gpio_pin_has_adc(uint8_t pin) {
    return pin >= COPROC_GPIO_ADC_FIRST_PIN && pin <= COPROC_GPIO_ADC_LAST_PIN;
}

static uint8_t coproc_gpio_set_mode(uint8_t pin, uint8_t mode) {
    if(mode > COPROC_GPIO_MODE_PULL_DOWN) return COPROC_GPIO_STATUS_BAD_ARG;

    coproc_bus_release_pin(pin);
    coproc_gpio_claim(pin);
    // gpio_init() hands the pin to SIO as an input driving low, which also
    // undoes a previous adc_gpio_init() (that one turns the digital input off).
    gpio_init(pin);
    gpio_set_input_enabled(pin, true);
    switch(mode) {
    case COPROC_GPIO_MODE_OUTPUT:
        gpio_disable_pulls(pin);
        gpio_set_dir(pin, GPIO_OUT);
        break;
    case COPROC_GPIO_MODE_PULL_UP:
        gpio_set_dir(pin, GPIO_IN);
        gpio_pull_up(pin);
        break;
    case COPROC_GPIO_MODE_PULL_DOWN:
        gpio_set_dir(pin, GPIO_IN);
        gpio_pull_down(pin);
        break;
    default: // COPROC_GPIO_MODE_INPUT
        gpio_set_dir(pin, GPIO_IN);
        gpio_disable_pulls(pin);
        break;
    }
    return COPROC_GPIO_STATUS_OK;
}

static uint8_t coproc_gpio_adc_read(uint8_t pin, uint16_t* value) {
    static bool adc_ready = false;
    if(!coproc_gpio_pin_has_adc(pin)) return COPROC_GPIO_STATUS_NO_ADC;
    if(bench_uses_adc()) return COPROC_GPIO_STATUS_BUSY;

    if(!adc_ready) {
        adc_init();
        adc_ready = true;
    }
    coproc_bus_release_pin(pin);
    // Analog mode: digital input and pulls off. A later MODE op turns the
    // pin back into a digital one.
    adc_gpio_init(pin);
    adc_select_input(pin - COPROC_GPIO_ADC_FIRST_PIN);
    *value = adc_read();
    return COPROC_GPIO_STATUS_OK;
}

static uint8_t coproc_gpio_run_record(uint8_t op, uint8_t pin, uint8_t arg, uint16_t* value) {
    *value = 0;
    if(!coproc_gpio_pin_allowed(pin)) return COPROC_GPIO_STATUS_BAD_PIN;

    switch(op) {
    case COPROC_GPIO_OP_MODE:
        return coproc_gpio_set_mode(pin, arg);
    case COPROC_GPIO_OP_WRITE:
        if(gpio_get_function(pin) != GPIO_FUNC_SIO || !gpio_is_dir_out(pin))
            return COPROC_GPIO_STATUS_NOT_OUTPUT;
        gpio_put(pin, arg != 0);
        return COPROC_GPIO_STATUS_OK;
    case COPROC_GPIO_OP_READ:
        *value = gpio_get(pin) ? 1 : 0;
        return COPROC_GPIO_STATUS_OK;
    case COPROC_GPIO_OP_ADC:
        return coproc_gpio_adc_read(pin, value);
    case COPROC_GPIO_OP_EDGE:
        return coproc_gpio_set_edge(pin, arg);
    default:
        return COPROC_GPIO_STATUS_BAD_OP;
    }
}

bool coproc_gpio_run(
    const uint8_t* in,
    size_t in_size,
    uint8_t* out,
    size_t out_cap,
    size_t* out_size) {
    if(in_size == 0 || in_size % COPROC_GPIO_RECORD_SIZE != 0) return false;
    if(in_size > out_cap) return false; // one 3-byte result per 3-byte record

    for(size_t i = 0; i < in_size; i += COPROC_GPIO_RECORD_SIZE) {
        uint16_t value = 0;
        out[i] = coproc_gpio_run_record(in[i], in[i + 1], in[i + 2], &value);
        out[i + 1] = (uint8_t)(value & 0xFF);
        out[i + 2] = (uint8_t)(value >> 8);
    }
    *out_size = in_size;
    return true;
}

void coproc_gpio_init(void) {
    coproc_register_task(COPROC_TASK_GPIO, coproc_gpio_run);
    coproc_register_event_source(COPROC_TASK_GPIO, edge_source);
    // Sets the handler that all pins share; no pin is watched yet.
    gpio_set_irq_enabled_with_callback(16, 0, true, edge_irq);
}
