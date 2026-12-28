# The Bench capture core alone, without HDMI, USB and FreeRTOS, for the
# RP2040 emulator (run.mjs). The serial protocol is on UART 0.
cmake_minimum_required(VERSION 3.12)
set(VGM "${CMAKE_CURRENT_LIST_DIR}/../../..")
set(PICO_SDK_PATH "${VGM}/lib/pico_sdk")
include("${PICO_SDK_PATH}/external/pico_sdk_import.cmake")
project(bench_rp2040 C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

add_executable(bench_rp2040
    main.c
    ${VGM}/app/bench/bench_window.c
    ${VGM}/app/bench/bench_runs.c
    ${VGM}/app/bench/bench_scan.c
    ${VGM}/app/bench/bench_engine.c
    ${VGM}/app/bench/bench_sigrok.c
    ${VGM}/app/bench/bench_synth.c
    ${VGM}/app/bench/bench_pattern.c
    ${VGM}/app/bench/bench_scope.c
    ${VGM}/app/bench/bench_job.c
    ${VGM}/app/bench/bench_live.c
    ${VGM}/app/bench/bench_hw_rp2040.c
    ${VGM}/app/bench/bench_gen_rp2040.c
)
target_include_directories(bench_rp2040 PRIVATE ${VGM}/app/bench)
target_compile_options(bench_rp2040 PRIVATE -Wall -Wextra)
target_link_libraries(bench_rp2040 pico_stdlib hardware_adc hardware_dma hardware_pio hardware_pwm)
pico_enable_stdio_uart(bench_rp2040 0)
pico_enable_stdio_usb(bench_rp2040 0)
