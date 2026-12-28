/*
 * The generator on the RP2040. Patterns come from a state machine that a DMA
 * channel feeds; a second one starts it again for the next pass. PWM comes
 * from the PWM slices.
 */
#include "bench_hw.h"
#include "bench_window.h"

#include <hardware/clocks.h>
#include <hardware/dma.h>
#include <hardware/gpio.h>
#include <hardware/pio.h>
#include <hardware/pio_instructions.h>
#include <hardware/pwm.h>

static struct {
    bool active;
    bool loop;
    int data;
    int control;
    PIO pio;
    int sm;
    uint offset;
    uint32_t pins;
    const uint32_t* start; // read by the control channel
    uint16_t code[3];
    pio_program_t program;
} play;

// A step takes 3 cycles and one more for each count in its high half.
static const pio_program_t* player_program(bool open_drain) {
    play.code[0] = pio_encode_out(open_drain ? pio_pindirs : pio_pins, 16);
    play.code[1] = pio_encode_out(pio_x, 16);
    play.code[2] = pio_encode_jmp_x_dec(2);
    play.program = (pio_program_t){.instructions = play.code, .length = 3, .origin = -1};
    return &play.program;
}

BenchHwError bench_hw_pattern_start(const BenchPattern* pattern, bool loop) {
    if(play.active || !pattern->count) return BenchHwBusy;
    const pio_program_t* program = player_program(pattern->open_drain);

    play.data = dma_claim_unused_channel(false);
    if(play.data < 0) return BenchHwBusy;
    play.control = dma_claim_unused_channel(false);
    if(play.control < 0) {
        dma_channel_unclaim(play.data);
        return BenchHwBusy;
    }
    play.sm = -1;
    for(uint8_t i = 0; i < 2 && play.sm < 0; i++) {
        play.pio = i == 0 ? pio1 : pio0;
        if(!pio_can_add_program(play.pio, program)) continue;
        play.sm = pio_claim_unused_sm(play.pio, false);
    }
    if(play.sm < 0) {
        dma_channel_unclaim(play.data);
        dma_channel_unclaim(play.control);
        return BenchHwBusy;
    }
    play.offset = pio_add_program(play.pio, program);

    play.pins = 0;
    for(uint8_t channel = 0; channel < BENCH_CHANNELS; channel++) {
        if(pattern->channels & (1u << channel)) play.pins |= 1u << bench_channel_pin(channel);
    }
    // Begin with the first step's levels, so that the pins don't twitch.
    const uint32_t first = pattern->words[0] << BENCH_PATTERN_BASE_PIN;
    if(pattern->open_drain) {
        pio_sm_set_pins_with_mask(play.pio, play.sm, 0, play.pins);
        pio_sm_set_pindirs_with_mask(play.pio, play.sm, first, play.pins);
    } else {
        pio_sm_set_pins_with_mask(play.pio, play.sm, first, play.pins);
        pio_sm_set_pindirs_with_mask(play.pio, play.sm, play.pins, play.pins);
    }

    pio_sm_config config = pio_get_default_sm_config();
    sm_config_set_wrap(&config, play.offset, play.offset + program->length - 1);
    sm_config_set_out_pins(&config, BENCH_PATTERN_BASE_PIN, 16);
    sm_config_set_out_shift(&config, true, true, 32);
    sm_config_set_fifo_join(&config, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv_int_frac(&config, pattern->divider >> 8, pattern->divider & 0xFF);
    pio_sm_init(play.pio, play.sm, play.offset, &config);

    play.loop = loop;
    play.start = pattern->words;
    dma_channel_config data = dma_channel_get_default_config(play.data);
    channel_config_set_dreq(&data, pio_get_dreq(play.pio, play.sm, true));
    if(loop) channel_config_set_chain_to(&data, play.control);
    dma_channel_configure(
        play.data, &data, &play.pio->txf[play.sm], pattern->words, pattern->count, false);
    dma_channel_config control = dma_channel_get_default_config(play.control);
    channel_config_set_read_increment(&control, false);
    dma_channel_configure(
        play.control, &control, &dma_hw->ch[play.data].al3_read_addr_trig, &play.start, 1, false);
    dma_channel_start(play.data);

    for(uint8_t pin = 0; pin < NUM_BANK0_GPIOS; pin++) {
        if(!(play.pins & (1u << pin))) continue;
        gpio_set_pulls(pin, pattern->open_drain, false);
        gpio_set_function(pin, play.pio == pio0 ? GPIO_FUNC_PIO0 : GPIO_FUNC_PIO1);
    }
    play.active = true;
    play.pio->fdebug = 1u << (PIO_FDEBUG_TXSTALL_LSB + play.sm);
    pio_sm_set_enabled(play.pio, play.sm, true);
    return BenchHwOk;
}

bool bench_hw_pattern_running(void) {
    if(!play.active) return false;
    if(play.loop || dma_channel_is_busy(play.data)) return true;
    // The last step is over when the state machine waits for another.
    return !(play.pio->fdebug & (1u << (PIO_FDEBUG_TXSTALL_LSB + play.sm)));
}

static void float_pin(uint8_t pin) {
    gpio_init(pin); // an input
    gpio_disable_pulls(pin);
}

void bench_hw_pattern_stop(void) {
    if(!play.active) return;
    play.active = false;
    for(uint8_t pin = 0; pin < NUM_BANK0_GPIOS; pin++) {
        if(play.pins & (1u << pin)) float_pin(pin);
    }
    // Off first, so that ending one can't start the other.
    hw_clear_bits(&dma_hw->ch[play.control].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
    hw_clear_bits(&dma_hw->ch[play.data].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
    dma_hw->abort = (1u << play.data) | (1u << play.control);
    dma_channel_wait_for_finish_blocking(play.data);
    dma_channel_wait_for_finish_blocking(play.control);
    dma_channel_unclaim(play.data);
    dma_channel_unclaim(play.control);
    pio_sm_set_enabled(play.pio, play.sm, false);
    pio_remove_program(play.pio, &play.program, play.offset);
    pio_sm_unclaim(play.pio, play.sm);
}

// ---- PWM -----------------------------------------------------------------

static uint32_t pwm_pins;
static struct {
    uint32_t frequency; // that was asked for
    uint32_t top;
} slices[NUM_PWM_SLICES];

bool bench_hw_pwm_start(uint8_t pin, uint32_t* frequency, uint16_t duty) {
    // PicoDVI's clock pair uses the slice of GPIO 24 and 25.
    if(pin == 24 || pin == 25 || duty > 1000 || !*frequency) return false;
    const uint8_t slice = pwm_gpio_to_slice_num(pin);
    const uint32_t partner = 1u << (pin ^ 1u);
    const bool shared = (pwm_pins & partner) != 0;
    if(shared && slices[slice].frequency != *frequency) return false;

    // The finest steps that the frequency allows: the smallest divider, in
    // sixteenths, that brings the period into 16 bits.
    const uint64_t clock = (uint64_t)BENCH_CLK_SYS_HZ * 16u;
    uint32_t divider = (clock / *frequency + 65534u) / 65535u;
    if(divider < 16) divider = 16;
    if(divider > 0xFFF) return false; // below 15.1 Hz
    const uint64_t pace = (uint64_t)*frequency * divider;
    const uint32_t period = (clock + pace / 2) / pace;
    if(period < 2) return false;

    if(!shared) {
        slices[slice].frequency = *frequency;
        slices[slice].top = period - 1;
        pwm_config config = pwm_get_default_config();
        pwm_config_set_clkdiv_int_frac(&config, divider >> 4, divider & 0xF);
        pwm_config_set_wrap(&config, period - 1);
        pwm_init(slice, &config, true);
    }
    pwm_set_gpio_level(pin, (period * duty + 500) / 1000);
    gpio_disable_pulls(pin);
    gpio_set_function(pin, GPIO_FUNC_PWM);
    pwm_pins |= 1u << pin;
    *frequency = (clock + (uint64_t)divider * period / 2) / ((uint64_t)divider * period);
    return true;
}

void bench_hw_pwm_stop(uint8_t pin) {
    if(!(pwm_pins & (1u << pin))) return;
    pwm_pins &= ~(1u << pin);
    float_pin(pin);
    if(!(pwm_pins & (1u << (pin ^ 1u)))) pwm_set_enabled(pwm_gpio_to_slice_num(pin), false);
}
