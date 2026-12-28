// See CMakeLists.txt.
#include <malloc.h>
#include <stdlib.h>

#include <hardware/uart.h>
#include <pico/stdlib.h>

#include "bench_hw.h"
#include "bench_job.h"
#include "bench_live.h"
#include "bench_runs.h"
#include "bench_sigrok.h"

static uint8_t blocks_used;

uint32_t* bench_hw_pattern_alloc(uint32_t words) {
    return malloc(words * 4);
}
void bench_hw_pattern_free(uint32_t* words) {
    free(words);
}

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

void bench_live_screen(bool open) {
    (void)open;
}

// "?" asks for the number of the big screen's picture, "#" for the picture.
static void send_picture(void) {
    static uint32_t rate;
    const BenchLivePicture* picture = bench_live_picture();
    uart_write_blocking(uart0, picture->high, BENCH_LIVE_POINTS);
    uart_write_blocking(uart0, picture->low, BENCH_LIVE_POINTS);
    for(uint8_t i = 0; i < BENCH_LIVE_CHANNELS; i++) {
        rate = picture->frequency[i];
        uart_write_blocking(uart0, (const uint8_t*)&rate, 4);
    }
    uart_putc_raw(uart0, picture->triggered);
}

// "=" starts a job as the Flipper sends it: size (two bytes, low one first) and
// the job. The answer comes back in the same form.
static void run_job(void) {
    static uint8_t in[4096], out[4096];
    size_t size = uart_getc(uart0);
    size |= (size_t)uart_getc(uart0) << 8;
    for(size_t i = 0; i < size; i++) in[i] = uart_getc(uart0);
    size_t answer = 0;
    bench_job_run(in, size, out, sizeof(out), &answer, false);
    uart_putc_raw(uart0, answer);
    uart_putc_raw(uart0, answer >> 8);
    for(size_t i = 0; i < answer; i++) uart_putc_raw(uart0, out[i]);
}

int main(void) {
    set_sys_clock_khz(BENCH_CLK_SYS_HZ / 1000, true);
    uart_init(uart0, 115200);
    gpio_set_function(0, GPIO_FUNC_UART);
    gpio_set_function(1, GPIO_FUNC_UART);

    static BenchSigrok server;
    bench_sigrok_init(&server);
    uart_putc_raw(uart0, 'B'); // ready
    while(true) {
        while(uart_is_readable(uart0)) {
            const uint8_t byte = uart_getc(uart0);
            if(byte == '=') {
                run_job();
                continue;
            }
            if(byte == '?' && bench_live_is_on()) {
                uart_putc_raw(uart0, bench_live_picture()->count);
                continue;
            }
            if(byte == '#' && bench_live_is_on()) {
                send_picture();
                continue;
            }
            bench_sigrok_receive(&server, &byte, 1);
        }
        bench_engine_poll();
        bench_live_poll(to_ms_since_boot(get_absolute_time()), true);
        uint8_t data[256];
        const size_t size = bench_sigrok_transmit(&server, data, sizeof(data));
        for(size_t i = 0; i < size; i++) uart_putc_raw(uart0, data[i]);
    }
}
