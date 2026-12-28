// See CMakeLists.txt. On UART 0: "J", the size (2 bytes) and a job; the answer
// is the same with the result. "E" asks for an event, which may be empty.
#include <hardware/uart.h>
#include <pico/stdlib.h>

#include "coproc.h"
#include "coproc_bus.h"
#include "coproc_gpio.h"

static CoprocHandler bus;
static CoprocEventSource events;

bool coproc_gpio_pin_allowed(uint8_t pin) {
    return pin == 16 || pin == 17 || (pin >= 21 && pin <= 29);
}
void coproc_gpio_claim(uint8_t pin) {
    (void)pin;
}
void coproc_register_task(uint8_t task_type, CoprocHandler handler) {
    (void)task_type;
    bus = handler;
}
void coproc_register_event_source(uint8_t task_type, CoprocEventSource source) {
    (void)task_type;
    events = source;
}

int main(void) {
    static uint8_t in[COPROC_MAX_MESSAGE_SIZE], out[COPROC_MAX_MESSAGE_SIZE];
    uart_init(uart0, 115200);
    gpio_set_function(0, GPIO_FUNC_UART);
    gpio_set_function(1, GPIO_FUNC_UART);
    coproc_bus_init();
    uart_putc_raw(uart0, 'B'); // ready
    while(true) {
        const char what = uart_getc(uart0);
        size_t size = 0;
        if(what == 'E') {
            if(events(NULL, 0)) size = events(out, sizeof(out));
        } else {
            size_t in_size = uart_getc(uart0);
            in_size |= (size_t)uart_getc(uart0) << 8;
            for(size_t i = 0; i < in_size; i++) in[i] = uart_getc(uart0);
            if(!bus(in, in_size, out, sizeof(out), &size)) size = 0;
        }
        uart_putc_raw(uart0, what);
        uart_putc_raw(uart0, (char)size);
        uart_putc_raw(uart0, (char)(size >> 8));
        uart_write_blocking(uart0, out, size);
    }
}
