#include "bench_synth.h"

bool bench_synth_uart(
    const BenchSynthUart* uart,
    uint32_t rate,
    const uint8_t* data,
    size_t size,
    BenchSynthSink sink,
    void* context) {
    if(uart->tx >= BENCH_CHANNELS || uart->baud == 0 || rate < uart->baud * 2u) return false;
    if(uart->data_bits < 5 || uart->data_bits > 8) return false;
    const uint16_t line = 1u << uart->tx;
    // Bit edges are placed by the running time, so the rounding never adds up.
    uint64_t bits = 0;
    uint64_t placed = 0;

#define SEND(level, length)                                                             \
    do {                                                                                \
        bits += (length);                                                               \
        const uint64_t until = (bits * rate + uart->baud / 2) / uart->baud;             \
        if(!sink(context, ((level) != 0) != uart->inverted ? line : 0, until - placed)) \
            return false;                                                               \
        placed = until;                                                                 \
    } while(0)

    for(size_t i = 0; i < size; i++) {
        SEND(0, 1);
        uint8_t ones = 0;
        for(uint8_t bit = 0; bit < uart->data_bits; bit++) {
            const uint8_t level = (data[i] >> bit) & 1;
            ones += level;
            SEND(level, 1);
        }
        if(uart->parity != 'N') SEND((ones & 1) != (uart->parity == 'O'), 1);
        SEND(1, uart->stop_bits);
    }
    if(uart->gap_bits) SEND(1, uart->gap_bits);
#undef SEND
    return true;
}

typedef struct {
    uint16_t scl;
    uint16_t sda;
    BenchSynthSink sink;
    void* context;
} I2cLines;

static bool i2c_put(const I2cLines* lines, bool scl, bool sda, uint32_t quarters) {
    return lines->sink(
        lines->context, (scl ? lines->scl : 0) | (sda ? lines->sda : 0), quarters);
}

static bool i2c_bit(const I2cLines* lines, bool sda) {
    return i2c_put(lines, false, sda, 2) && i2c_put(lines, true, sda, 2);
}

static bool i2c_byte(const I2cLines* lines, uint8_t byte, bool ack) {
    for(uint8_t bit = 0; bit < 8; bit++) {
        if(!i2c_bit(lines, byte & (0x80 >> bit))) return false;
    }
    return i2c_bit(lines, !ack);
}

bool bench_synth_i2c(
    const BenchSynthI2c* i2c,
    const uint8_t* data,
    size_t size,
    BenchSynthSink sink,
    void* context) {
    if(i2c->scl >= BENCH_CHANNELS || i2c->sda >= BENCH_CHANNELS || i2c->scl == i2c->sda) {
        return false;
    }
    const I2cLines lines = {
        .scl = 1u << i2c->scl,
        .sda = 1u << i2c->sda,
        .sink = sink,
        .context = context,
    };
    // Start: SDA falls while SCL is high.
    if(!i2c_put(&lines, true, true, 4) || !i2c_put(&lines, true, false, 2)) return false;
    if(!i2c_put(&lines, false, false, 1)) return false;
    if(!i2c_byte(&lines, (i2c->address << 1) | i2c->read, !i2c->nack)) return false;
    for(size_t i = 0; i < size; i++) {
        // Whoever reads ends the transfer with a high acknowledge bit.
        const bool ack = !i2c->nack && !(i2c->read && i + 1 == size);
        if(!i2c_byte(&lines, data[i], ack)) return false;
    }
    // Stop: SDA rises while SCL is high.
    return i2c_put(&lines, false, false, 2) && i2c_put(&lines, true, false, 2) &&
           i2c_put(&lines, true, true, 4);
}

bool bench_synth_spi(
    const BenchSynthSpi* spi,
    const uint8_t* data,
    size_t size,
    BenchSynthSink sink,
    void* context) {
    if(spi->sck >= BENCH_CHANNELS || spi->mosi >= BENCH_CHANNELS || spi->sck == spi->mosi ||
       spi->mode > 3) {
        return false;
    }
    if(spi->cs != 0xFF && (spi->cs >= BENCH_CHANNELS || spi->cs == spi->sck || spi->cs == spi->mosi)) {
        return false;
    }
    const uint16_t sck = 1u << spi->sck;
    const uint16_t mosi = 1u << spi->mosi;
    const uint16_t cs = spi->cs == 0xFF ? 0 : 1u << spi->cs;
    const uint16_t idle = spi->mode & 2 ? sck : 0;
    const uint16_t active = idle ^ sck;
    const bool late = spi->mode & 1; // sampled on the second edge

    if(!sink(context, cs | idle, 4) || !sink(context, idle, 2)) return false;
    uint16_t level = 0;
    for(size_t i = 0; i < size; i++) {
        for(uint8_t bit = 0; bit < 8; bit++) {
            const uint8_t position = spi->lsb_first ? bit : 7 - bit;
            level = (data[i] >> position) & 1 ? mosi : 0;
            if(!sink(context, (late ? active : idle) | level, 2)) return false;
            if(!sink(context, (late ? idle : active) | level, 2)) return false;
        }
    }
    return sink(context, idle | level, 2) && sink(context, cs | idle, 4);
}
