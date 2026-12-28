# The bus expander alone (app/coproc_bus.c and its hardware layer), for the
# RP2040 emulator (run.mjs). Jobs come in over UART 0.
cmake_minimum_required(VERSION 3.12)
set(VGM "${CMAKE_CURRENT_LIST_DIR}/../..")
set(PICO_SDK_PATH "${VGM}/lib/pico_sdk")
include("${PICO_SDK_PATH}/external/pico_sdk_import.cmake")
project(bus_rp2040 C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

add_executable(bus_rp2040 main.c ${VGM}/app/coproc_bus.c ${VGM}/app/bus_hw_rp2040.c)
target_include_directories(bus_rp2040 PRIVATE ${VGM}/app)
target_compile_options(bus_rp2040 PRIVATE -Wall -Wextra)
target_link_libraries(bus_rp2040
    pico_stdlib hardware_dma hardware_i2c hardware_pio hardware_pwm)
pico_enable_stdio_uart(bus_rp2040 0)
pico_enable_stdio_usb(bus_rp2040 0)
