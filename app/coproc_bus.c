#include "coproc_bus.h"
#include "bus_hw.h"
#include "coproc.h"
#include "coproc_gpio.h"

#include <string.h>

typedef enum {
    OwnerNone,
    OwnerPwm,
    OwnerI2c0,
    OwnerI2c1,
    OwnerSpi,
    OwnerUart,
} Owner;

#define PINS 30

static uint8_t owners[PINS]; // Owner of each pin
static uint32_t pwm_hz[PINS / 2]; // of the pins 2n and 2n + 1, as asked for
static uint8_t spi_miso = BUS_PIN_NONE;
static uint8_t uart_tx = BUS_PIN_NONE;

static uint16_t get16(const uint8_t* p) {
    return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t get32(const uint8_t* p) {
    return get16(p) | (uint32_t)get16(p + 2) << 16;
}

static size_t put32(uint8_t* p, uint32_t value) {
    for(int i = 0; i < 4; i++) p[i] = (uint8_t)(value >> (8 * i));
    return 4;
}

static bool owned(Owner owner) {
    for(uint8_t pin = 0; pin < PINS; pin++) {
        if(owners[pin] == owner) return true;
    }
    return false;
}

// Gives up the bus with all its pins, if it is open.
static void close_bus(Owner owner) {
    if(!owned(owner)) return;
    switch(owner) {
    case OwnerI2c0:
    case OwnerI2c1:
        bus_hw_i2c_close(owner - OwnerI2c0);
        break;
    case OwnerSpi:
        bus_hw_spi_close();
        break;
    case OwnerUart:
        bus_hw_uart_close();
        break;
    default:
        return;
    }
    for(uint8_t pin = 0; pin < PINS; pin++) {
        if(owners[pin] != owner) continue;
        owners[pin] = OwnerNone;
        bus_hw_pin_reset(pin);
    }
}

void coproc_bus_release_pin(uint8_t pin) {
    if(pin >= PINS) return;
    if(owners[pin] == OwnerPwm) {
        bus_hw_pwm_stop(pin);
        owners[pin] = OwnerNone;
        bus_hw_pin_reset(pin);
    } else if(owners[pin] != OwnerNone) {
        close_bus(owners[pin]);
    }
}

// Whether `owner` may have these pins (BUS_PIN_NONE is skipped).
static uint8_t check_pins(Owner owner, const uint8_t* pins, uint8_t count) {
    for(uint8_t i = 0; i < count; i++) {
        if(pins[i] == BUS_PIN_NONE) continue;
        if(!coproc_gpio_pin_allowed(pins[i])) return COPROC_BUS_STATUS_BAD_PIN;
        for(uint8_t j = 0; j < i; j++) {
            if(pins[i] == pins[j]) return COPROC_BUS_STATUS_BAD_ARG;
        }
        if(owners[pins[i]] != OwnerNone && owners[pins[i]] != owner) {
            return COPROC_BUS_STATUS_PIN_BUSY;
        }
    }
    return COPROC_BUS_STATUS_OK;
}

static void take_pins(Owner owner, const uint8_t* pins, uint8_t count) {
    for(uint8_t i = 0; i < count; i++) {
        if(pins[i] == BUS_PIN_NONE) continue;
        owners[pins[i]] = owner;
        coproc_gpio_claim(pins[i]);
    }
}

// On failure the pins that the hardware layer has already touched are inputs.
static void reset_pins(const uint8_t* pins, uint8_t count) {
    for(uint8_t i = 0; i < count; i++) {
        if(pins[i] != BUS_PIN_NONE) bus_hw_pin_reset(pins[i]);
    }
}

static uint8_t run_pwm(const uint8_t* in, uint8_t* out, size_t* out_size) {
    const uint8_t pin = in[0];
    const uint32_t hz = get32(&in[1]);
    const uint16_t duty = get16(&in[5]);
    uint8_t status = check_pins(OwnerPwm, &pin, 1);
    if(status != COPROC_BUS_STATUS_OK) return status;
    if(duty > 10000 || !hz) return COPROC_BUS_STATUS_BAD_ARG;
    // The two pins of a slice share its counter
    if(owners[pin ^ 1] == OwnerPwm && pwm_hz[pin / 2] != hz) return COPROC_BUS_STATUS_PAIR_FREQ;

    uint32_t actual;
    status = bus_hw_pwm_set(pin, hz, duty, &actual);
    if(status != COPROC_BUS_STATUS_OK) return status;
    pwm_hz[pin / 2] = hz;
    take_pins(OwnerPwm, &pin, 1);
    *out_size = put32(out, actual);
    return status;
}

int coproc_bus_i2c_of(uint8_t sda, uint8_t scl) {
    // SDA is on every even pin and SCL on the one after it, the two blocks in turn
    if(sda % 2 || scl != sda + 1) return -1;
    return sda / 2 % 2;
}

static uint8_t run_i2c_open(const uint8_t* in, uint8_t* out, size_t* out_size) {
    const uint8_t pins[2] = {in[0], in[1]};
    const uint32_t hz = get32(&in[2]);
    const int bus = coproc_bus_i2c_of(pins[0], pins[1]);
    if(bus < 0) return COPROC_BUS_STATUS_BAD_PIN;
    const Owner owner = OwnerI2c0 + bus;
    uint8_t status = check_pins(owner, pins, 2);
    if(status != COPROC_BUS_STATUS_OK) return status;
    if(hz < 1000 || hz > 1000000) return COPROC_BUS_STATUS_BAD_ARG;

    close_bus(owner);
    uint32_t actual;
    status = bus_hw_i2c_open((uint8_t)bus, pins[0], pins[1], hz, &actual);
    if(status != COPROC_BUS_STATUS_OK) {
        reset_pins(pins, 2);
        return status;
    }
    take_pins(owner, pins, 2);
    out[0] = (uint8_t)bus;
    *out_size = 1 + put32(&out[1], actual);
    return status;
}

static bool i2c_address_ok(uint8_t address) {
    return address >= 0x08 && address <= 0x77; // the others are reserved
}

static uint8_t run_i2c_transfer(
    const uint8_t* in,
    size_t in_size,
    uint8_t* out,
    size_t out_cap,
    size_t* out_size) {
    const uint8_t bus = in[0];
    const uint8_t address = in[1];
    const uint16_t read_size = get16(&in[2]);
    const uint32_t timeout_us = in[4] * 10000u;
    in += 5;
    in_size -= 5;
    if(bus > 1 || !i2c_address_ok(address) || !timeout_us || read_size > out_cap ||
       !(read_size + in_size)) {
        return COPROC_BUS_STATUS_BAD_ARG;
    }
    if(!owned(OwnerI2c0 + bus)) return COPROC_BUS_STATUS_NOT_OPEN;
    const uint8_t status =
        bus_hw_i2c_transfer(bus, address, in, in_size, out, read_size, timeout_us);
    if(status == COPROC_BUS_STATUS_OK) *out_size = read_size;
    return status;
}

static uint8_t run_i2c_scan(const uint8_t* in, uint8_t* out, size_t out_cap, size_t* out_size) {
    const uint8_t bus = in[0];
    if(bus > 1) return COPROC_BUS_STATUS_BAD_ARG;
    if(!owned(OwnerI2c0 + bus)) return COPROC_BUS_STATUS_NOT_OPEN;
    size_t found = 0;
    for(uint8_t address = 0; address < 0x80; address++) {
        if(!i2c_address_ok(address)) continue;
        uint8_t unused;
        const uint8_t status = bus_hw_i2c_transfer(bus, address, NULL, 0, &unused, 1, 10000);
        // One that hangs would hang at every address
        if(status == COPROC_BUS_STATUS_TIMEOUT) return status;
        if(status == COPROC_BUS_STATUS_OK && found < out_cap) out[found++] = address;
    }
    *out_size = found;
    return COPROC_BUS_STATUS_OK;
}

static uint8_t run_spi_open(const uint8_t* in, uint8_t* out, size_t* out_size) {
    const BusSpi spi = {
        .sck = in[0],
        .mosi = in[1],
        .miso = in[2],
        .cs = in[3],
        .mode = in[4],
        .hz = get32(&in[5]),
    };
    if(spi.sck == BUS_PIN_NONE) return COPROC_BUS_STATUS_BAD_PIN;
    uint8_t status = check_pins(OwnerSpi, in, 4);
    if(status != COPROC_BUS_STATUS_OK) return status;
    if(spi.mode > 3) return COPROC_BUS_STATUS_BAD_ARG;
    if(spi.mosi == BUS_PIN_NONE && spi.miso == BUS_PIN_NONE) return COPROC_BUS_STATUS_BAD_ARG;

    close_bus(OwnerSpi);
    uint32_t actual;
    status = bus_hw_spi_open(&spi, &actual);
    if(status != COPROC_BUS_STATUS_OK) {
        reset_pins(in, 4);
        return status;
    }
    take_pins(OwnerSpi, in, 4);
    spi_miso = spi.miso;
    *out_size = put32(out, actual);
    return status;
}

static uint8_t run_spi_transfer(
    const uint8_t* in,
    size_t in_size,
    uint8_t* out,
    size_t out_cap,
    size_t* out_size) {
    const uint8_t flags = in[0];
    const uint16_t read_size = get16(&in[1]);
    in += 3;
    in_size -= 3;
    const bool duplex = flags & COPROC_BUS_SPI_DUPLEX;
    const size_t result_size = read_size + (duplex ? in_size : 0);
    if(flags & ~(COPROC_BUS_SPI_HOLD_CS | COPROC_BUS_SPI_DUPLEX) || result_size > out_cap) {
        return COPROC_BUS_STATUS_BAD_ARG;
    }
    if(!owned(OwnerSpi)) return COPROC_BUS_STATUS_NOT_OPEN;
    if(result_size && spi_miso == BUS_PIN_NONE) return COPROC_BUS_STATUS_BAD_PIN;

    bus_hw_spi_select(true);
    bus_hw_spi_transfer(in, duplex ? out : NULL, in_size);
    bus_hw_spi_transfer(NULL, duplex ? out + in_size : out, read_size);
    if(!(flags & COPROC_BUS_SPI_HOLD_CS)) bus_hw_spi_select(false);
    *out_size = result_size;
    return COPROC_BUS_STATUS_OK;
}

static uint8_t run_uart_open(const uint8_t* in, uint8_t* out, size_t* out_size) {
    const uint32_t baud = get32(&in[2]);
    uint8_t status = check_pins(OwnerUart, in, 2);
    if(status != COPROC_BUS_STATUS_OK) return status;
    if(in[0] == BUS_PIN_NONE && in[1] == BUS_PIN_NONE) return COPROC_BUS_STATUS_BAD_ARG;

    close_bus(OwnerUart);
    uint32_t actual;
    status = bus_hw_uart_open(in[0], in[1], baud, &actual);
    if(status != COPROC_BUS_STATUS_OK) {
        reset_pins(in, 2);
        return status;
    }
    take_pins(OwnerUart, in, 2);
    uart_tx = in[0];
    *out_size = put32(out, actual);
    return status;
}

static uint8_t run_uart_write(const uint8_t* in, size_t in_size, uint8_t* out, size_t* out_size) {
    if(!owned(OwnerUart)) return COPROC_BUS_STATUS_NOT_OPEN;
    if(uart_tx == BUS_PIN_NONE) return COPROC_BUS_STATUS_BAD_PIN;
    // Not for as long as it takes: at a low baud rate the Flipper would think
    // that the job is lost. It sends the rest again.
    const size_t taken = bus_hw_uart_write(in, in_size, 200000);
    out[0] = (uint8_t)taken;
    out[1] = (uint8_t)(taken >> 8);
    *out_size = 2;
    return COPROC_BUS_STATUS_OK;
}

static uint8_t run_record(
    uint8_t op,
    const uint8_t* in,
    size_t in_size,
    uint8_t* out,
    size_t out_cap,
    size_t* out_size) {
    static const struct {
        uint8_t op;
        uint8_t in_size; // at least, for the ops with `more`
        bool more;
        uint8_t out_size; // at least
    } sizes[] = {
        {COPROC_BUS_OP_RELEASE, 1, false, 0},
        {COPROC_BUS_OP_PWM, 7, false, 4},
        {COPROC_BUS_OP_I2C_OPEN, 6, false, 5},
        {COPROC_BUS_OP_I2C_TRANSFER, 5, true, 0},
        {COPROC_BUS_OP_I2C_SCAN, 1, false, 0},
        {COPROC_BUS_OP_SPI_OPEN, 9, false, 4},
        {COPROC_BUS_OP_SPI_TRANSFER, 3, true, 0},
        {COPROC_BUS_OP_UART_OPEN, 6, false, 4},
        {COPROC_BUS_OP_UART_WRITE, 0, true, 2},
    };
    size_t i = 0;
    while(sizes[i].op != op) {
        if(++i == sizeof(sizes) / sizeof(sizes[0])) return COPROC_BUS_STATUS_BAD_OP;
    }
    if(in_size < sizes[i].in_size || (in_size > sizes[i].in_size && !sizes[i].more) ||
       out_cap < sizes[i].out_size) {
        return COPROC_BUS_STATUS_BAD_ARG;
    }

    switch(op) {
    case COPROC_BUS_OP_RELEASE:
        if(!coproc_gpio_pin_allowed(in[0])) return COPROC_BUS_STATUS_BAD_PIN;
        coproc_bus_release_pin(in[0]);
        return COPROC_BUS_STATUS_OK;
    case COPROC_BUS_OP_PWM:
        return run_pwm(in, out, out_size);
    case COPROC_BUS_OP_I2C_OPEN:
        return run_i2c_open(in, out, out_size);
    case COPROC_BUS_OP_I2C_TRANSFER:
        return run_i2c_transfer(in, in_size, out, out_cap, out_size);
    case COPROC_BUS_OP_I2C_SCAN:
        return run_i2c_scan(in, out, out_cap, out_size);
    case COPROC_BUS_OP_SPI_OPEN:
        return run_spi_open(in, out, out_size);
    case COPROC_BUS_OP_SPI_TRANSFER:
        return run_spi_transfer(in, in_size, out, out_cap, out_size);
    case COPROC_BUS_OP_UART_OPEN:
        return run_uart_open(in, out, out_size);
    default: // COPROC_BUS_OP_UART_WRITE
        return run_uart_write(in, in_size, out, out_size);
    }
}

bool coproc_bus_run(
    const uint8_t* in,
    size_t in_size,
    uint8_t* out,
    size_t out_cap,
    size_t* out_size) {
    // Checked as a whole first, so that a cut-off job does nothing
    size_t at = 0;
    while(at < in_size) {
        if(in_size - at < COPROC_BUS_HEADER_SIZE) return false;
        const size_t size = get16(&in[at + 1]);
        at += COPROC_BUS_HEADER_SIZE;
        if(size > in_size - at) return false;
        at += size;
    }
    if(!in_size) return false;

    *out_size = 0;
    for(at = 0; at < in_size && out_cap - *out_size >= COPROC_BUS_HEADER_SIZE;) {
        const uint8_t op = in[at];
        const size_t size = get16(&in[at + 1]);
        uint8_t* reply = out + *out_size;
        size_t reply_size = 0;
        reply[0] = run_record(
            op,
            in + at + COPROC_BUS_HEADER_SIZE,
            size,
            reply + COPROC_BUS_HEADER_SIZE,
            out_cap - *out_size - COPROC_BUS_HEADER_SIZE,
            &reply_size);
        reply[1] = (uint8_t)reply_size;
        reply[2] = (uint8_t)(reply_size >> 8);
        at += COPROC_BUS_HEADER_SIZE + size;
        *out_size += COPROC_BUS_HEADER_SIZE + reply_size;
    }
    return true;
}

static size_t uart_source(uint8_t* out, size_t out_cap) {
    bool lost;
    if(!out) return bus_hw_uart_read(NULL, 0, &lost);
    const size_t size = bus_hw_uart_read(out + 2, out_cap - 2, &lost);
    if(!size) return 0;
    out[0] = COPROC_BUS_OP_UART_OPEN;
    out[1] = lost;
    return size + 2;
}

void coproc_bus_init(void) {
    memset(owners, OwnerNone, sizeof(owners));
    coproc_register_task(COPROC_TASK_BUS, coproc_bus_run);
    coproc_register_event_source(COPROC_TASK_BUS, uart_source);
}
