/*
 * The RP2040 that uart.c and the coprocessor code see, and the program around
 * them. The link UART is a socket (file descriptor 3); commands from the test
 * come in on stdin, one per line, and what the hardware does is told on stdout:
 *
 *   pin N 0|1|-     what the outside drives pin N with (-: nothing)
 *   wire A B        pins A and B are connected
 *   adc N RAW       the raw sample that an ADC pin reads
 *   usb 0|1         a computer is plugged into the VGM's USB-C port
 *   serial HEX      these bytes come in on the bus expander's UART
 *   event T N       coproc_event_send(): task T, N counted bytes
 */
#include "sim_hw.h"
#include "sim_bench.h"
#include "coproc.h"
#include "frame.h"
#include "led.h"
#include "led_state.h"
#include "sim_usb.h"
#include "uart.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <FreeRTOS.h>
#include <task.h>

void sim_bus_serial(const char* hex);

#define LINK_FD 3
#define PINS    30

void sim_say(const char* text) {
    // Not stdio: a task switched out inside it would keep its lock.
    const ssize_t n = write(1, text, strlen(text));
    (void)n;
}

uint32_t time_us_32(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000000ull + t.tv_nsec / 1000);
}

uint32_t save_and_disable_interrupts(void) {
    taskENTER_CRITICAL();
    return 0;
}

void restore_interrupts(uint32_t status) {
    (void)status;
    taskEXIT_CRITICAL();
}

// Link UART -----------------------------------------------------------------

static uint8_t rx_data[4096];
static size_t rx_size, rx_at;
static void (*rx_handler)(void);

void irq_set_exclusive_handler(uint num, void (*handler)(void)) {
    if(num == UART0_IRQ) rx_handler = handler;
}
void uart_set_baudrate(uart_inst_t* uart, uint baud) {
    (void)uart;
    char line[32];
    snprintf(line, sizeof(line), "baud %u\n", baud);
    sim_say(line);
}
bool uart_is_readable(uart_inst_t* uart) {
    (void)uart;
    return rx_at < rx_size;
}
char uart_getc(uart_inst_t* uart) {
    (void)uart;
    return (char)rx_data[rx_at++];
}
void uart_write_blocking(uart_inst_t* uart, const uint8_t* data, size_t size) {
    (void)uart;
    while(size) {
        const ssize_t n = write(LINK_FD, data, size);
        if(n > 0) {
            data += n;
            size -= (size_t)n;
        } else if(errno != EAGAIN && errno != EINTR) {
            _exit(0);
        }
    }
}
void uart_putc_raw(uart_inst_t* uart, char c) {
    uart_write_blocking(uart, (const uint8_t*)&c, 1);
}

// Pins ----------------------------------------------------------------------

typedef struct {
    uint fn;
    bool out, level, up, down, driven, drive;
    int wire;
    uint16_t adc;
    uint32_t irq;
    bool last;
} Pin;

static Pin pins[PINS];
static uint adc_input;
static gpio_irq_callback_t irq_callback;

static bool pin_level_of(const Pin* p, bool* driven) {
    *driven = true;
    if(p->fn == GPIO_FUNC_SIO && p->out) return p->level;
    if(p->driven) return p->drive;
    *driven = false;
    return p->up;
}

bool gpio_get(uint pin) {
    bool driven;
    bool level = pin_level_of(&pins[pin], &driven);
    if(!driven && pins[pin].wire >= 0) {
        bool other_driven;
        const bool other = pin_level_of(&pins[pins[pin].wire], &other_driven);
        if(other_driven) level = other;
    }
    return level;
}

static void pins_changed(void) {
    for(uint i = 0; i < PINS; i++) {
        const bool level = gpio_get(i);
        if(level == pins[i].last) continue;
        pins[i].last = level;
        const uint32_t event = level ? GPIO_IRQ_EDGE_RISE : GPIO_IRQ_EDGE_FALL;
        if((pins[i].irq & event) && irq_callback) irq_callback(i, event);
    }
}

void gpio_set_function(uint pin, uint fn) { pins[pin].fn = fn; pins_changed(); }
uint gpio_get_function(uint pin) { return pins[pin].fn; }
void gpio_set_dir(uint pin, bool out) { pins[pin].out = out; pins_changed(); }
bool gpio_is_dir_out(uint pin) { return pins[pin].out; }
void gpio_put(uint pin, bool level) { pins[pin].level = level; pins_changed(); }
void gpio_set_pulls(uint pin, bool up, bool down) {
    pins[pin].up = up;
    pins[pin].down = down;
    pins_changed();
}
void gpio_init(uint pin) {
    pins[pin].out = false;
    pins[pin].level = false;
    gpio_set_function(pin, GPIO_FUNC_SIO);
}
void gpio_set_irq_enabled(uint pin, uint32_t events, bool enabled) {
    if(enabled) pins[pin].irq |= events;
    else pins[pin].irq &= ~events;
}
void gpio_set_irq_enabled_with_callback(
    uint pin, uint32_t events, bool enabled, gpio_irq_callback_t callback) {
    irq_callback = callback;
    gpio_set_irq_enabled(pin, events, enabled);
}
void adc_select_input(uint input) { adc_input = input; }
uint16_t adc_read(void) { return pins[26 + adc_input].adc; }

// What else uart.c uses -----------------------------------------------------

void led_release_pin(uint8_t pin) { (void)pin; }
void led_state_wait(void) {}
void led_state_active(void) {}
void frame_parse_data(uint8_t orientation, const frame_t* frame, uint32_t timeout_ms) {
    (void)timeout_ms;
    char line[32];
    snprintf(line, sizeof(line), "frame %u %u\n", orientation, frame->data[0]);
    sim_say(line);
}

// The program ---------------------------------------------------------------

static void command(const char* line) {
    int a, b;
    char c;
    if(sscanf(line, "pin %d %c", &a, &c) == 2) {
        pins[a].driven = c != '-';
        pins[a].drive = c == '1';
        pins_changed();
    } else if(sscanf(line, "wire %d %d", &a, &b) == 2) {
        pins[a].wire = b;
        pins[b].wire = a;
        pins_changed();
    } else if(sscanf(line, "adc %d %d", &a, &b) == 2) {
        pins[a].adc = (uint16_t)b;
    } else if(sscanf(line, "usb %d", &a) == 1) {
        sim_usb_plugged = a != 0;
    } else if(!strncmp(line, "serial ", 7)) {
        sim_bus_serial(line + 7);
    } else if(sscanf(line, "event %d %d", &a, &b) == 2) {
        static uint8_t data[COPROC_MAX_MESSAGE_SIZE];
        for(int i = 0; i < b; i++) data[i] = (uint8_t)i;
        sim_say(coproc_event_send((uint8_t)a, data, (size_t)b) ? "event sent\n" : "event dropped\n");
        return;
    }
    sim_say("ok\n");
}

// Stands in for the interrupts: every tick it looks for bytes and commands.
static void hardware_task(void* unused) {
    (void)unused;
    static char line[128];
    static size_t length;
    for(;;) {
        const ssize_t n = read(LINK_FD, rx_data, sizeof(rx_data));
        if(n == 0) _exit(0); // the test is over
        if(n > 0) {
            rx_at = 0;
            rx_size = (size_t)n;
            if(rx_handler) rx_handler();
        }
        char c;
        while(read(0, &c, 1) == 1) {
            if(c != '\n') {
                if(length < sizeof(line) - 1) line[length++] = c;
                continue;
            }
            line[length] = 0;
            length = 0;
            command(line);
        }
        sim_bench_tick();
        vTaskDelay(1);
    }
}

int main(void) {
    for(int i = 0; i < PINS; i++) pins[i] = (Pin){.fn = GPIO_FUNC_NULL, .wire = -1};
    fcntl(LINK_FD, F_SETFL, O_NONBLOCK);
    fcntl(0, F_SETFL, O_NONBLOCK);
    signal(SIGPIPE, SIG_IGN);
    uart_protocol_init();
    coproc_init();
    sim_bench_init();
    xTaskCreate(hardware_task, "hardware", 4096, NULL, 2, NULL);
    vTaskStartScheduler();
    return 0;
}
