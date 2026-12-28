// See CMakeLists.txt.
#include <malloc.h>
#include <stdlib.h>

#include <hardware/uart.h>
#include <pico/stdlib.h>

#include "bench_hw.h"
#include "bench_runs.h"
#include "bench_sigrok.h"

static uint8_t blocks_used;

uint32_t* bench_hw_block_alloc(void) {
    if(blocks_used == 20) return NULL;
    blocks_used++;
    return malloc(BENCH_BLOCK_SIZE);
}
void bench_hw_block_free(uint32_t* block) {
    blocks_used--;
    free(block);
}
void bench_hw_led_release(bool released) {
    (void)released;
}

int main(void) {
    uart_init(uart0, 115200);
    gpio_set_function(0, GPIO_FUNC_UART);
    gpio_set_function(1, GPIO_FUNC_UART);

    static BenchSigrok server;
    bench_sigrok_init(&server);
    uart_putc_raw(uart0, 'B'); // ready
    while(true) {
        while(uart_is_readable(uart0)) {
            const uint8_t byte = uart_getc(uart0);
            bench_sigrok_receive(&server, &byte, 1);
        }
        bench_engine_poll();
        uint8_t data[256];
        const size_t size = bench_sigrok_transmit(&server, data, sizeof(data));
        for(size_t i = 0; i < size; i++) uart_putc_raw(uart0, data[i]);
    }
}
