cmake_minimum_required(VERSION 3.12)
project(vgm_sim C)
set(CMAKE_C_STANDARD 11)
get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(APP "${ROOT}/app")

list(APPEND CMAKE_MODULE_PATH "${ROOT}/lib/nanopb/extra")
find_package(Nanopb REQUIRED)
file(GLOB PROTO "${ROOT}/assets/flipperzero-protobuf/*.proto")
nanopb_generate_cpp(PB_SRC PB_HDR RELPATH "${ROOT}/assets" ${PROTO})

file(READ "${ROOT}/VERSION" V)
string(REGEX MATCH "^([0-9]+)\\.([0-9]+)\\.([0-9]+)" V "${V}")

set(KERNEL "${ROOT}/lib/freertos_kernel")
set(PORT "${KERNEL}/portable/ThirdParty/GCC/Posix")
file(GLOB APP_COPROC "${APP}/coproc*.c")
file(GLOB APP_DESKTOP "${APP}/desktop/*.c")

# The Bench without the parts that need the RP2040, see tests/bench
set(BENCH_TESTS "${ROOT}/tests/bench")
foreach(part window runs scan engine synth pattern scope job live screen)
	list(APPEND BENCH "${APP}/bench/bench_${part}.c")
endforeach()
list(APPEND BENCH ${BENCH_TESTS}/fake_hw.c ${BENCH_TESTS}/demo_signal.c)

add_executable(vgm_sim
	sim.c
	sim_usb.c
	sim_bus.c
	sim_bench.c
	${BENCH}
	${APP}/uart.c
	${APP}/bitmaps.c
	${APP_COPROC}
	${APP_DESKTOP}
	${APP}/heatshrink/heatshrink_encoder.c
	${APP}/heatshrink/heatshrink_decoder.c
	${PB_SRC} ${PB_HDR}
	${KERNEL}/list.c ${KERNEL}/queue.c ${KERNEL}/stream_buffer.c
	${KERNEL}/tasks.c ${KERNEL}/timers.c
	${KERNEL}/portable/MemMang/heap_3.c
	${PORT}/port.c ${PORT}/utils/wait_for_event.c
)
# The simulated headers come first, so that they stand in for the Pico SDK's.
target_include_directories(vgm_sim PRIVATE
	${CMAKE_CURRENT_LIST_DIR} ${CMAKE_CURRENT_LIST_DIR}/stubs ${APP}
	${APP}/bench ${BENCH_TESTS}
	${KERNEL}/include ${PORT} ${PORT}/utils
	${NANOPB_INCLUDE_DIRS} ${CMAKE_CURRENT_BINARY_DIR}
)
target_compile_definitions(vgm_sim PRIVATE
	PB_ENABLE_MALLOC VGM_SIM=1 projCOVERAGE_TEST=0 FW_VERSION="${CMAKE_MATCH_0}"
	FW_VERSION_MAJOR=${CMAKE_MATCH_1} FW_VERSION_MINOR=${CMAKE_MATCH_2} FW_VERSION_PATCH=${CMAKE_MATCH_3}
)
target_compile_options(vgm_sim PRIVATE -g -O1)
set_source_files_properties(sim.c sim_usb.c sim_bus.c sim_bench.c ${BENCH} ${APP}/uart.c ${APP_COPROC} ${APP_DESKTOP}
	PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wno-missing-field-initializers;-Wno-format-truncation;-fsanitize=undefined;-fno-sanitize-recover=undefined")
target_link_libraries(vgm_sim PRIVATE pthread m)
target_link_options(vgm_sim PRIVATE -fsanitize=undefined 
	-Wl,--wrap=uart_link_set_listener,--wrap=desktop_render,--wrap=gfx_text,--wrap=gfx_text_fit,--wrap=desktop_view_open)
