#pragma once
/*
 * Bus expander for the COPROC_TASK_BUS task: PWM, I2C, SPI and a UART on the
 * VGM's breakout pins, for the Flipper to use.
 *
 * Job payload: records of [u8 op][u16 size LE][`size` bytes].
 * Result: for each record, in the same order,
 * [u8 status][u16 size LE][`size` bytes]. A record that is refused doesn't stop
 * the ones after it. If the results get bigger than a message, they end early:
 * the records without one have not been run. All numbers are little-endian.
 *
 * Must stay in sync with CoprocBusOp and CoprocBusStatus in Flipware's
 * applications/services/coproc/coproc.h.
 *
 *   op               payload                                       result
 *   RELEASE          u8 pin                                        -
 *   PWM              u8 pin, u32 Hz, u16 duty (0 to 10000)         u32 actual Hz
 *   I2C_OPEN         u8 sda, u8 scl, u32 Hz                        u8 bus, u32 actual Hz
 *   I2C_TRANSFER     u8 bus, u8 address, u16 bytes to read,        the bytes read
 *                    u8 timeout in 10 ms, bytes to write
 *   I2C_SCAN         u8 bus                                        the addresses that answer
 *   SPI_OPEN         u8 sck, mosi, miso, cs, mode, u32 Hz          u32 actual Hz
 *   SPI_TRANSFER     u8 flags, u16 bytes to read, bytes to write   the bytes read
 *   UART_OPEN        u8 tx, u8 rx, u32 baud                        u32 actual baud
 *   UART_WRITE       bytes                                         u16 bytes taken
 *
 * RELEASE makes a pin an input again, and closes the bus that it belongs to.
 * So does setting its mode with the GPIO task. Opening a bus again changes its
 * settings. A pin that a different bus uses is refused.
 *
 * What the UART receives comes as events of this task:
 * [u8 COPROC_BUS_OP_UART_OPEN][u8 1 if bytes were lost before these][bytes].
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COPROC_BUS_HEADER_SIZE 3

#define COPROC_BUS_OP_RELEASE      0x00
#define COPROC_BUS_OP_PWM          0x10
#define COPROC_BUS_OP_I2C_OPEN     0x20
#define COPROC_BUS_OP_I2C_TRANSFER 0x21
#define COPROC_BUS_OP_I2C_SCAN     0x22
#define COPROC_BUS_OP_SPI_OPEN     0x30
#define COPROC_BUS_OP_SPI_TRANSFER 0x31
#define COPROC_BUS_OP_UART_OPEN    0x40
#define COPROC_BUS_OP_UART_WRITE   0x41

// Leave CS low after the transfer, for one that goes on with the next record.
#define COPROC_BUS_SPI_HOLD_CS (1u << 0)
// Return what comes in during the write as well, before the bytes to read.
#define COPROC_BUS_SPI_DUPLEX  (1u << 1)

#define COPROC_BUS_STATUS_OK        0
#define COPROC_BUS_STATUS_BAD_PIN   1 // not on the breakout, or not able to do this
#define COPROC_BUS_STATUS_BAD_OP    2
#define COPROC_BUS_STATUS_BAD_ARG   3
#define COPROC_BUS_STATUS_PIN_BUSY  4 // another bus uses it: release it first
#define COPROC_BUS_STATUS_NOT_OPEN  5
#define COPROC_BUS_STATUS_NO_ACK    6 // I2C: nobody answered, or not all the way
#define COPROC_BUS_STATUS_TIMEOUT   7 // I2C: something holds the bus
#define COPROC_BUS_STATUS_NO_ROOM   8 // PIO or DMA is taken (the logic analyzer?)
#define COPROC_BUS_STATUS_PAIR_FREQ 9 // PWM: its pair pin has another frequency

// Registers the task and its events.
void coproc_bus_init(void);

bool coproc_bus_run(
    const uint8_t* in,
    size_t in_size,
    uint8_t* out,
    size_t out_cap,
    size_t* out_size);

// The I2C block that can have this pair: 0, 1, or -1 for none.
int coproc_bus_i2c_of(uint8_t sda, uint8_t scl);

// The pin gets another use: closes the bus that it belongs to.
void coproc_bus_release_pin(uint8_t pin);

#ifdef __cplusplus
}
#endif
