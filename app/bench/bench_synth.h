#pragma once
/*
 * Builds the signals of common buses as runs, for the generator's replayer.
 * Values are channel masks like everywhere else. For open-drain buses a 1 is
 * a released line.
 */
#include "bench_types.h"

// Takes the next run; false when there is no room.
typedef bool (*BenchSynthSink)(void* context, uint16_t value, uint32_t count);

typedef struct {
    uint8_t tx; // channel
    uint32_t baud;
    uint8_t data_bits; // 5-8
    char parity; // 'N', 'E' or 'O'
    uint8_t stop_bits; // 1 or 2
    bool inverted;
    uint32_t gap_bits; // idle time after the last byte
} BenchSynthUart;

typedef struct {
    uint8_t scl;
    uint8_t sda;
    uint8_t address; // 7 bits
    bool read; // the data is then what a device answers
    bool nack; // leave the acknowledge bits high
} BenchSynthI2c;

typedef struct {
    uint8_t sck;
    uint8_t mosi;
    uint8_t cs; // 0xFF: none
    uint8_t mode; // 0-3
    bool lsb_first;
} BenchSynthSpi;

// rate is in samples per second. I2C and SPI take four samples per bit.
bool bench_synth_uart(
    const BenchSynthUart* uart,
    uint32_t rate,
    const uint8_t* data,
    size_t size,
    BenchSynthSink sink,
    void* context);
bool bench_synth_i2c(
    const BenchSynthI2c* i2c,
    const uint8_t* data,
    size_t size,
    BenchSynthSink sink,
    void* context);
bool bench_synth_spi(
    const BenchSynthSpi* spi,
    const uint8_t* data,
    size_t size,
    BenchSynthSink sink,
    void* context);
