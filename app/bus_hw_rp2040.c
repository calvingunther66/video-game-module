#include "bus_hw.h"

#include <hardware/clocks.h>
#include <hardware/dma.h>
#include <hardware/gpio.h>
#include <hardware/i2c.h>
#include <hardware/pio.h>
#include <hardware/pwm.h>
#include <hardware/sync.h>
#include <pico/stdlib.h>
#include <string.h>

void bus_hw_pin_reset(uint8_t pin) {
    gpio_set_outover(pin, GPIO_OVERRIDE_NORMAL);
    gpio_init(pin);
    gpio_disable_pulls(pin);
}

// PWM ------------------------------------------------------------------------

// libdvi makes the HDMI clock with the PWM slice of this pin (frame.c takes
// picodvi_dvi_cfg), which is also that of GPIO 24 and 25.
#define HDMI_CLOCK_PIN 8

uint8_t bus_hw_pwm_set(uint8_t pin, uint32_t hz, uint16_t duty, uint32_t* actual_hz) {
    const uint slice = pwm_gpio_to_slice_num(pin);
    if(slice == pwm_gpio_to_slice_num(HDMI_CLOCK_PIN)) return COPROC_BUS_STATUS_BAD_PIN;

    // The smallest divider (in 16ths) that gets a period into the counter: the
    // more counts, the finer the duty. The counter stops one short of its end
    // so that a level of 100 % still fits.
    const uint32_t clock = clock_get_hz(clk_sys);
    const uint64_t period16 = ((uint64_t)clock * 16 + hz / 2) / hz;
    uint32_t divider = (uint32_t)((period16 + 65534) / 65535);
    if(divider < 16) divider = 16;
    const uint32_t counts = (uint32_t)(period16 / divider);
    if(divider > 0xFFF || counts < 4) return COPROC_BUS_STATUS_BAD_ARG;

    // The new end and level count from the next lap on, so nothing jumps
    pwm_set_clkdiv_int_frac(slice, (uint8_t)(divider >> 4), divider & 0xF);
    pwm_set_wrap(slice, (uint16_t)(counts - 1));
    pwm_set_gpio_level(pin, (uint16_t)(((uint64_t)counts * duty + 5000) / 10000));
    gpio_set_function(pin, GPIO_FUNC_PWM);
    pwm_set_enabled(slice, true);
    *actual_hz = (uint32_t)((uint64_t)clock * 16 / ((uint64_t)divider * counts));
    return COPROC_BUS_STATUS_OK;
}

void bus_hw_pwm_stop(uint8_t pin) {
    // The slice keeps counting: its other pin may be in use
    pwm_set_gpio_level(pin, 0);
}

// I2C ------------------------------------------------------------------------

static i2c_inst_t* i2c_of(uint8_t bus) {
    return bus ? i2c1 : i2c0;
}

// A device that was cut off in the middle of a byte may hold SDA low until it
// has had the rest of its clocks.
static void i2c_free_bus(uint8_t sda, uint8_t scl) {
    gpio_init(sda);
    gpio_init(scl);
    gpio_pull_up(sda);
    gpio_pull_up(scl);
    busy_wait_us(10);
    for(int i = 0; i < 9 && !gpio_get(sda); i++) {
        gpio_set_dir(scl, GPIO_OUT); // drives low
        busy_wait_us(5);
        gpio_set_dir(scl, GPIO_IN);
        busy_wait_us(5);
    }
}

uint8_t bus_hw_i2c_open(uint8_t bus, uint8_t sda, uint8_t scl, uint32_t hz, uint32_t* actual_hz) {
    i2c_free_bus(sda, scl);
    *actual_hz = i2c_init(i2c_of(bus), hz);
    gpio_set_function(sda, GPIO_FUNC_I2C);
    gpio_set_function(scl, GPIO_FUNC_I2C);
    // Weak, but enough for a short wire to a board without its own
    gpio_pull_up(sda);
    gpio_pull_up(scl);
    return COPROC_BUS_STATUS_OK;
}

void bus_hw_i2c_close(uint8_t bus) {
    i2c_deinit(i2c_of(bus));
}

// The SDK says how many bytes went through: fewer when the device stopped
// acknowledging them.
static uint8_t i2c_status(int result, size_t size) {
    if(result == (int)size) return COPROC_BUS_STATUS_OK;
    return result == PICO_ERROR_TIMEOUT ? COPROC_BUS_STATUS_TIMEOUT : COPROC_BUS_STATUS_NO_ACK;
}

uint8_t bus_hw_i2c_transfer(
    uint8_t bus,
    uint8_t address,
    const uint8_t* out,
    size_t out_size,
    uint8_t* in,
    size_t in_size,
    uint32_t timeout_us) {
    i2c_inst_t* i2c = i2c_of(bus);
    if(out_size) {
        const uint8_t status = i2c_status(
            i2c_write_timeout_us(i2c, address, out, out_size, in_size != 0, timeout_us), out_size);
        if(status != COPROC_BUS_STATUS_OK) return status;
    }
    if(!in_size) return COPROC_BUS_STATUS_OK;
    return i2c_status(
        i2c_read_timeout_us(i2c, address, in, in_size, false, timeout_us), in_size);
}

// PIO ------------------------------------------------------------------------

typedef struct {
    PIO pio; // NULL: not in use
    uint sm;
    uint offset;
    const pio_program_t* program;
} Machine;

static bool machine_take(Machine* machine, const pio_program_t* program) {
    // HDMI has three of pio0's four state machines
    PIO const pios[2] = {pio1, pio0};
    for(int i = 0; i < 2; i++) {
        if(!pio_can_add_program(pios[i], program)) continue;
        const int sm = pio_claim_unused_sm(pios[i], false);
        if(sm < 0) continue;
        *machine = (Machine){
            .pio = pios[i],
            .sm = (uint)sm,
            .offset = pio_add_program(pios[i], program),
            .program = program,
        };
        return true;
    }
    return false;
}

static void machine_give(Machine* machine) {
    if(!machine->pio) return;
    pio_sm_set_enabled(machine->pio, machine->sm, false);
    pio_remove_program(machine->pio, machine->program, machine->offset);
    pio_sm_unclaim(machine->pio, machine->sm);
    machine->pio = NULL;
}

// The clock divider, in 256ths, for a program that takes `cycles` for a bit;
// 0 if there is none. Never faster than asked for.
static uint32_t machine_divider(uint32_t cycles, uint32_t hz) {
    if(!hz) return 0;
    const uint64_t divider = ((uint64_t)clock_get_hz(clk_sys) * 256 / cycles + hz - 1) / hz;
    if(divider > 0xFFFFFF) return 0;
    return divider < 256 ? 256 : (uint32_t)divider;
}

static uint32_t machine_rate(uint32_t cycles, uint32_t divider) {
    return (uint32_t)((uint64_t)clock_get_hz(clk_sys) * 256 / cycles / divider);
}

static pio_sm_config machine_config(const Machine* machine, uint32_t divider) {
    pio_sm_config config = pio_get_default_sm_config();
    sm_config_set_wrap(
        &config, machine->offset, machine->offset + machine->program->length - 1);
    sm_config_set_clkdiv_int_frac(&config, (uint16_t)(divider >> 8), (uint8_t)divider);
    return config;
}

static void machine_drive(const Machine* machine, uint8_t pin, bool level) {
    pio_sm_set_pins_with_mask(machine->pio, machine->sm, (uint32_t)level << pin, 1u << pin);
    pio_sm_set_pindirs_with_mask(machine->pio, machine->sm, 1u << pin, 1u << pin);
    pio_gpio_init(machine->pio, pin);
}

// SPI ------------------------------------------------------------------------

// The SPI and UART programs are those of the Pico SDK's examples (spi.pio,
// uart_tx.pio, uart_rx.pio; Copyright (c) 2020 Raspberry Pi (Trading) Ltd.,
// BSD-3-Clause), assembled. SCK is the side-set pin; four cycles a bit.
#define SPI_CYCLES 4

static const uint16_t spi_cpha0_code[] = {
    0x6101, // out pins, 1 side 0 [1]
    0x5101, // in pins, 1  side 1 [1]
};
static const uint16_t spi_cpha1_code[] = {
    0x6021, // out x, 1    side 0
    0xb101, // mov pins, x side 1 [1]
    0x4001, // in pins, 1  side 0
};
static const pio_program_t spi_programs[2] = {
    {.instructions = spi_cpha0_code, .length = 2, .origin = -1},
    {.instructions = spi_cpha1_code, .length = 3, .origin = -1},
};

static Machine spi_machine;
static uint8_t spi_cs = BUS_PIN_NONE;
static uint32_t spi_bypass; // the MISO pin's bit

uint8_t bus_hw_spi_open(const BusSpi* spi, uint32_t* actual_hz) {
    const uint32_t divider = machine_divider(SPI_CYCLES, spi->hz);
    if(!divider) return COPROC_BUS_STATUS_BAD_ARG;
    if(!machine_take(&spi_machine, &spi_programs[spi->mode & 1])) {
        return COPROC_BUS_STATUS_NO_ROOM;
    }

    pio_sm_config config = machine_config(&spi_machine, divider);
    sm_config_set_sideset(&config, 1, false, false);
    sm_config_set_sideset_pins(&config, spi->sck);
    // Without a pin to drive, the program's `out` still counts the bits
    if(spi->mosi != BUS_PIN_NONE) sm_config_set_out_pins(&config, spi->mosi, 1);
    else sm_config_set_out_pins(&config, spi->sck, 0);
    if(spi->miso != BUS_PIN_NONE) sm_config_set_in_pins(&config, spi->miso);
    sm_config_set_out_shift(&config, false, true, 8);
    sm_config_set_in_shift(&config, false, true, 8);

    spi_cs = spi->cs;
    if(spi_cs != BUS_PIN_NONE) {
        gpio_init(spi_cs);
        gpio_put(spi_cs, true);
        gpio_set_dir(spi_cs, GPIO_OUT);
    }
    // Idle high is the same program with the clock turned over at the pin
    machine_drive(&spi_machine, spi->sck, false);
    gpio_set_outover(spi->sck, spi->mode & 2 ? GPIO_OVERRIDE_INVERT : GPIO_OVERRIDE_NORMAL);
    if(spi->mosi != BUS_PIN_NONE) machine_drive(&spi_machine, spi->mosi, false);
    if(spi->miso != BUS_PIN_NONE) {
        pio_sm_set_pindirs_with_mask(spi_machine.pio, spi_machine.sm, 0, 1u << spi->miso);
        pio_gpio_init(spi_machine.pio, spi->miso);
        gpio_pull_down(spi->miso); // reads 0 when nothing is there
        // Two cycles less until a level is seen, which counts at high rates
        spi_bypass = 1u << spi->miso;
        hw_set_bits(&spi_machine.pio->input_sync_bypass, spi_bypass);
    }
    pio_sm_init(spi_machine.pio, spi_machine.sm, spi_machine.offset, &config);
    pio_sm_set_enabled(spi_machine.pio, spi_machine.sm, true);
    *actual_hz = machine_rate(SPI_CYCLES, divider);
    return COPROC_BUS_STATUS_OK;
}

void bus_hw_spi_close(void) {
    hw_clear_bits(&spi_machine.pio->input_sync_bypass, spi_bypass);
    spi_bypass = 0;
    machine_give(&spi_machine);
    spi_cs = BUS_PIN_NONE;
}

void bus_hw_spi_select(bool selected) {
    if(spi_cs == BUS_PIN_NONE) return;
    busy_wait_us(1);
    gpio_put(spi_cs, !selected);
    busy_wait_us(1);
}

void bus_hw_spi_transfer(const uint8_t* out, uint8_t* in, size_t size) {
    // Byte accesses: a narrow write is repeated on all of the FIFO's lanes, so
    // that it is at the top, where the program takes it from.
    io_rw_8* tx = (io_rw_8*)&spi_machine.pio->txf[spi_machine.sm];
    io_rw_8* rx = (io_rw_8*)&spi_machine.pio->rxf[spi_machine.sm];
    size_t sent = 0, received = 0;
    while(received < size) {
        if(sent < size && !pio_sm_is_tx_fifo_full(spi_machine.pio, spi_machine.sm)) {
            *tx = out ? out[sent] : 0;
            sent++;
        }
        if(!pio_sm_is_rx_fifo_empty(spi_machine.pio, spi_machine.sm)) {
            const uint8_t byte = *rx;
            if(in) in[received] = byte;
            received++;
        }
    }
}

// UART -----------------------------------------------------------------------

#define UART_CYCLES 8

static const uint16_t uart_tx_code[] = {
    0x9fa0, // pull        side 1 [7]   the stop bit, or idle
    0xf727, // set x, 7    side 0 [7]   the start bit
    0x6001, // out pins, 1
    0x0642, // jmp x--, 2         [6]
};
static const pio_program_t uart_tx_program = {
    .instructions = uart_tx_code, .length = 4, .origin = -1};

static const uint16_t uart_rx_code[] = {
    0x2020, // wait 0 pin, 0            the start bit
    0xea27, // set x, 7          [10]   to the middle of the first bit
    0x4001, // in pins, 1
    0x0642, // jmp x--, 2        [6]
    0x00c7, // jmp pin, 7               the stop bit is there
    0x20a0, // wait 1 pin, 0            it isn't: drops the byte
    0x0000, // jmp 0
    0x8000, // push noblock
};
static const pio_program_t uart_rx_program = {
    .instructions = uart_rx_code, .length = 8, .origin = -1};

// DMA goes round in this, and uart_task takes the bytes out at least every
// 5 ms: up to 2 Mbaud that is less than a lap.
#define UART_RING_BITS 11
#define UART_RING_SIZE (1u << UART_RING_BITS)
static uint8_t uart_ring[UART_RING_SIZE] __attribute__((aligned(UART_RING_SIZE)));

static Machine uart_tx_machine, uart_rx_machine;
static uint32_t uart_baud;
static volatile int uart_dma = -1;
static uint32_t uart_taken; // bytes read out of the ring, ever

uint8_t bus_hw_uart_open(uint8_t tx, uint8_t rx, uint32_t baud, uint32_t* actual_baud) {
    const uint32_t divider = machine_divider(UART_CYCLES, baud);
    if(!divider || baud > 3000000) return COPROC_BUS_STATUS_BAD_ARG;
    uart_baud = machine_rate(UART_CYCLES, divider);
    *actual_baud = uart_baud;
    if((tx != BUS_PIN_NONE && !machine_take(&uart_tx_machine, &uart_tx_program)) ||
       (rx != BUS_PIN_NONE && !machine_take(&uart_rx_machine, &uart_rx_program))) {
        bus_hw_uart_close();
        return COPROC_BUS_STATUS_NO_ROOM;
    }

    if(tx != BUS_PIN_NONE) {
        pio_sm_config config = machine_config(&uart_tx_machine, divider);
        sm_config_set_sideset(&config, 2, true, false);
        sm_config_set_sideset_pins(&config, tx);
        sm_config_set_out_pins(&config, tx, 1);
        sm_config_set_out_shift(&config, true, false, 32);
        sm_config_set_fifo_join(&config, PIO_FIFO_JOIN_TX);
        machine_drive(&uart_tx_machine, tx, true);
        pio_sm_init(uart_tx_machine.pio, uart_tx_machine.sm, uart_tx_machine.offset, &config);
        pio_sm_set_enabled(uart_tx_machine.pio, uart_tx_machine.sm, true);
    }

    if(rx != BUS_PIN_NONE) {
        const int channel = dma_claim_unused_channel(false);
        if(channel < 0) {
            bus_hw_uart_close();
            return COPROC_BUS_STATUS_NO_ROOM;
        }
        PIO const pio = uart_rx_machine.pio;
        const uint sm = uart_rx_machine.sm;
        pio_sm_config config = machine_config(&uart_rx_machine, divider);
        sm_config_set_in_pins(&config, rx);
        sm_config_set_jmp_pin(&config, rx);
        sm_config_set_in_shift(&config, true, false, 32);
        sm_config_set_fifo_join(&config, PIO_FIFO_JOIN_RX);
        pio_sm_set_pindirs_with_mask(pio, sm, 0, 1u << rx);
        pio_gpio_init(pio, rx);
        gpio_pull_up(rx);

        dma_channel_config dma = dma_channel_get_default_config((uint)channel);
        channel_config_set_transfer_data_size(&dma, DMA_SIZE_8);
        channel_config_set_read_increment(&dma, false);
        channel_config_set_write_increment(&dma, true);
        channel_config_set_ring(&dma, true, UART_RING_BITS);
        channel_config_set_dreq(&dma, pio_get_dreq(pio, sm, false));
        // The bits are shifted in from the top, so a byte is in the top lane
        dma_channel_configure(
            (uint)channel, &dma, uart_ring, (const uint8_t*)&pio->rxf[sm] + 3, UINT32_MAX, true);
        pio_sm_init(pio, sm, uart_rx_machine.offset, &config);
        pio_sm_set_enabled(pio, sm, true);
        uart_taken = 0;
        uart_dma = channel;
    }
    return COPROC_BUS_STATUS_OK;
}

void bus_hw_uart_close(void) {
    const int channel = uart_dma;
    uart_dma = -1; // uart_task leaves it alone from here on
    machine_give(&uart_rx_machine);
    if(channel >= 0) {
        dma_channel_abort((uint)channel);
        dma_channel_unclaim((uint)channel);
    }
    if(uart_tx_machine.pio) {
        // Lets out what is left: the FIFO and the byte in the machine
        const uint32_t byte_us = 10 * 1000000 / uart_baud + 1;
        const uint32_t start = time_us_32();
        while(!pio_sm_is_tx_fifo_empty(uart_tx_machine.pio, uart_tx_machine.sm) &&
              time_us_32() - start < 10 * byte_us) {
        }
        busy_wait_us(2 * byte_us);
    }
    machine_give(&uart_tx_machine);
}

size_t bus_hw_uart_write(const uint8_t* data, size_t size, uint32_t timeout_us) {
    const uint32_t start = time_us_32();
    size_t sent = 0;
    while(sent < size) {
        if(!pio_sm_is_tx_fifo_full(uart_tx_machine.pio, uart_tx_machine.sm)) {
            uart_tx_machine.pio->txf[uart_tx_machine.sm] = data[sent++];
        } else if(time_us_32() - start > timeout_us) {
            break;
        }
    }
    return sent;
}

size_t bus_hw_uart_read(uint8_t* out, size_t out_cap, bool* lost) {
    // compute_task may close the port at any time
    const uint32_t interrupts = save_and_disable_interrupts();
    size_t size = 0;
    if(uart_dma >= 0) {
        const uint32_t written = UINT32_MAX - dma_hw->ch[uart_dma].transfer_count;
        const uint32_t waiting = written - uart_taken;
        if(!out) {
            size = waiting != 0;
        } else if(waiting) {
            *lost = waiting > UART_RING_SIZE;
            if(*lost) uart_taken = written - UART_RING_SIZE / 2; // that much isn't overtaken
            size = written - uart_taken;
            if(size > out_cap) size = out_cap;
            const size_t at = uart_taken % UART_RING_SIZE;
            const size_t first = size < UART_RING_SIZE - at ? size : UART_RING_SIZE - at;
            memcpy(out, uart_ring + at, first);
            memcpy(out + first, uart_ring, size - first);
            uart_taken += size;
        }
    }
    restore_interrupts(interrupts);
    return size;
}
