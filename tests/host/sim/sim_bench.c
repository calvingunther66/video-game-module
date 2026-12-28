// The Bench of the simulated module: the real jobs and capture engine on the
// pretend hardware of tests/bench, with its demo signals on the pins.
#include "sim_bench.h"
#include "bench/bench.h"
#include "bench_engine.h"
#include "bench_hw.h"
#include "bench_job.h"
#include "bench_live.h"
#include "coproc.h"
#include "demo_signal.h"
#include "fake_hw.h"

#include <time.h>
#include <FreeRTOS.h>
#include <task.h>

static bool run(const uint8_t* in, size_t in_size, uint8_t* out, size_t out_cap, size_t* out_size) {
    vTaskSuspendAll();
    const bool ok = bench_job_run(in, in_size, out, out_cap, out_size, false);
    xTaskResumeAll();
    return ok;
}

bool bench_uses_adc(void) {
    return bench_hw_adc_active();
}

// What bench.c does for the big screen
void bench_copy_live(BenchLivePicture* picture) {
    vTaskSuspendAll();
    *picture = *bench_live_picture();
    xTaskResumeAll();
}

bool bench_press_live(uint8_t key) {
    vTaskSuspendAll();
    const bool used = bench_live_key(key);
    xTaskResumeAll();
    return used;
}

void bench_select_live(uint8_t channel) {
    vTaskSuspendAll();
    bench_live_select(channel);
    xTaskResumeAll();
}

void bench_close_live(void) {
    vTaskSuspendAll();
    bench_live_show(false);
    xTaskResumeAll();
}

void bench_link_reset(void) {
    bench_close_live();
}

void sim_bench_init(void) {
    demo_signal_init();
    fake_reset(demo_pins, demo_analog);
    coproc_register_task(COPROC_TASK_BENCH, run);
}

void sim_bench_tick(void) {
    static struct timespec last;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double passed = (double)(now.tv_sec - last.tv_sec) + (double)(now.tv_nsec - last.tv_nsec) * 1e-9;
    last = now;
    if(passed > 0.005) passed = 0.005; // a busy computer slows the world
    vTaskSuspendAll();
    fake_advance(passed);
    bench_engine_poll();
    if(bench_live_is_on()) {
        bench_live_poll(xTaskGetTickCount() * portTICK_PERIOD_MS, !bench_job_holds());
    }
    xTaskResumeAll();
}
