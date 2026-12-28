/*
 * The Bench capture hardware on the RP2040.
 *
 * Logic: one PIO state machine runs a single instruction, IN PINS, n, and
 * pushes a word whenever 32 bits are full. A DMA channel moves the words to a
 * ring of memory blocks. A second channel loads the next block's address and
 * length into the first when it finishes one (LogicEntry), and a third takes
 * the second back to the top of the list, so the CPU has no part in it. An
 * entry that starts nothing ends the capture on an exact word.
 *
 * Trigger: a second state machine compares the pins in a tight loop and
 * raises an interrupt, whose handler ends the list some blocks further on.
 *
 * Analog: the ADC runs free over its inputs, and two channels do the same
 * with its results.
 *
 * State machines, program space and DMA channels are claimed when a capture
 * starts and freed when it stops. PicoDVI keeps PIO0 SM 0-2 and six channels.
 */
#include "bench_hw.h"
#include "bench_runs.h"

#include <string.h>

#include <hardware/adc.h>
#include <hardware/dma.h>
#include <hardware/gpio.h>
#include <hardware/irq.h>
#include <hardware/pio.h>
#include <hardware/pio_instructions.h>
#include <hardware/structs/padsbank0.h>
#include <hardware/timer.h>

#define MAX_BLOCKS     20u
#define MAX_ADC_BLOCKS 16u
// A block with fewer words left than this may end before its successor in the
// list can be changed.
#define STOP_MARGIN_WORDS 256u

#define ADC_CONVERSION_CYCLES 96u
#define FIRST_ANALOG_PIN      26u

// In the order of a DMA channel's AL3 registers. The last one starts it.
typedef struct {
    uint32_t ctrl;
    uint32_t write_addr;
    uint32_t transfer_count;
    uint32_t read_addr_trig;
} LogicEntry;

static LogicEntry logic_list[MAX_BLOCKS + 1];
static const LogicEntry* const logic_list_start = logic_list;
// Block addresses; read with address wrapping, hence the alignment.
static uint32_t adc_list[MAX_ADC_BLOCKS] __attribute__((aligned(MAX_ADC_BLOCKS * 4)));

static struct {
    bool active;
    BenchHwLogic plan;
    int data; // DMA channels
    int control;
    int rewind;
    PIO pio;
    int sm;
    uint offset;
    uint16_t instruction;
    uint8_t end_entry; // the one that starts nothing, 0xFF for an endless ring
    uint64_t end; // words written when the list ends there
    uint64_t started_us;

    PIO trigger_pio;
    int trigger_sm;
    uint trigger_offset;
    uint16_t trigger_code[32];
    pio_program_t trigger_program;
    volatile bool triggered;
    uint64_t trigger_position;
} logic;

static struct {
    bool active;
    BenchHwAdc plan;
    int data;
    int control;
    uint64_t started_us;
} adc;

// ---- shared --------------------------------------------------------------

static bool dma_claim(int* channels[], uint8_t count) {
    for(uint8_t i = 0; i < count; i++) {
        *channels[i] = dma_claim_unused_channel(false);
        if(*channels[i] >= 0) continue;
        while(i--) dma_channel_unclaim(*channels[i]);
        return false;
    }
    return true;
}

static void dma_release(const int* channels, uint8_t count) {
    // Disable them all first, so that ending one cannot start the next.
    uint32_t mask = 0;
    for(uint8_t i = 0; i < count; i++) {
        hw_clear_bits(&dma_hw->ch[channels[i]].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
        mask |= 1u << channels[i];
    }
    dma_hw->abort = mask;
    for(uint8_t i = 0; i < count; i++) {
        dma_channel_wait_for_finish_blocking(channels[i]);
        dma_channel_unclaim(channels[i]);
    }
}

// The ring only shows the position within a lap. The clock, which comes from
// the same crystal, says which lap it is.
static uint64_t unwrap(uint32_t place, uint32_t lap, uint64_t estimate) {
    if(estimate + lap / 2 < place) return place;
    const uint64_t laps = (estimate + lap / 2 - place) / lap;
    return laps * lap + place;
}

// ---- logic ---------------------------------------------------------------

// Claims a free state machine with room for the program, on either PIO.
static bool pio_take(const pio_program_t* program, PIO* pio, int* sm, uint* offset) {
    for(uint8_t i = 0; i < 2; i++) {
        PIO const candidate = i == 0 ? pio0 : pio1;
        if(!pio_can_add_program(candidate, program)) continue;
        const int free_sm = pio_claim_unused_sm(candidate, false);
        if(free_sm < 0) continue;
        *pio = candidate;
        *sm = free_sm;
        *offset = pio_add_program(candidate, program);
        return true;
    }
    return false;
}

static void pio_give(const pio_program_t* program, PIO pio, int sm, uint offset) {
    pio_sm_set_enabled(pio, sm, false);
    pio_remove_program(pio, program, offset);
    pio_sm_unclaim(pio, sm);
}

static const pio_program_t* sampler_program(void) {
    static pio_program_t program = {.length = 1, .origin = -1};
    program.instructions = &logic.instruction;
    return &program;
}

// The block being written and the place in it. False when the list has ended.
static bool logic_place(uint8_t* block, uint32_t* offset) {
    const dma_channel_hw_t* data = &dma_hw->ch[logic.data];
    const dma_channel_hw_t* control = &dma_hw->ch[logic.control];
    while(true) {
        const uint32_t next = control->read_addr;
        const uint32_t address = data->write_addr;
        if(control->read_addr != next) continue; // moved on in between
        if(logic.end_entry != 0xFF && next == (uint32_t)&logic_list[logic.end_entry + 1]) {
            return false;
        }
        // Between two blocks the registers show either one; both are right.
        for(uint8_t i = 0; i < logic.plan.block_count; i++) {
            const uint32_t place = (address - (uint32_t)logic.plan.blocks[i]) / 4u;
            if(place > BENCH_BLOCK_WORDS) continue;
            // Blocks can be neighbours: the end of one is the start of another.
            const uint32_t expected = (uint32_t)&logic_list[i + 1];
            if(place == BENCH_BLOCK_WORDS && next != expected) continue;
            *block = i;
            *offset = place;
            return true;
        }
    }
}

static uint64_t logic_estimate(void) {
    const uint64_t passed = time_us_64() - logic.started_us;
    return passed * (BENCH_CLK_SYS_HZ / 1000000u) * 256u * logic.plan.bits /
           ((uint64_t)logic.plan.divider * logic.plan.cycles * 32u);
}

bool bench_hw_logic_running(void) {
    if(!logic.active) return false;
    if(logic.end_entry == 0xFF) return true;
    // The control channel has loaded the last entry, and so nothing moves.
    return dma_hw->ch[logic.control].read_addr != (uint32_t)&logic_list[logic.end_entry + 1] ||
           dma_channel_is_busy(logic.control) || dma_channel_is_busy(logic.data);
}

uint64_t bench_hw_logic_position(void) {
    if(!logic.active) return logic.end;
    uint8_t block;
    uint32_t offset;
    if(!logic_place(&block, &offset)) return logic.end;
    const uint32_t place = block * BENCH_BLOCK_WORDS + offset;
    if(logic.plan.words) return place;
    return unwrap(place, logic.plan.block_count * BENCH_BLOCK_WORDS, logic_estimate());
}

bool bench_hw_logic_lost(void) {
    if(!logic.active) return false;
    const bool stalled = logic.pio->fdebug & (1u << (PIO_FDEBUG_RXSTALL_LSB + logic.sm));
    // Once the last word is stored the state machine has nowhere to go.
    return stalled && bench_hw_logic_running();
}

bool bench_hw_logic_triggered(uint64_t* position) {
    if(!logic.triggered) return false;
    *position = logic.trigger_position;
    return true;
}

static void __not_in_flash_func(trigger_irq)(void) {
    if(!logic.active || logic.trigger_sm < 0) return;
    if(!pio_interrupt_get(logic.trigger_pio, logic.trigger_sm)) return;
    pio_set_irqn_source_enabled(
        logic.trigger_pio, 1, pis_interrupt0 + logic.trigger_sm, false);
    pio_interrupt_clear(logic.trigger_pio, logic.trigger_sm);
    if(logic.triggered) return;

    // End the list so that this block, enough words after it, and no more are
    // written. Whole blocks are close enough.
    uint8_t block;
    uint32_t offset;
    if(!logic_place(&block, &offset)) return;
    const uint32_t left = BENCH_BLOCK_WORDS - offset;
    uint32_t extra = left < STOP_MARGIN_WORDS ? 1 : 0;
    const uint32_t post = logic.plan.trigger_post_words;
    if(post > left + extra * BENCH_BLOCK_WORDS) {
        extra = (post - left + BENCH_BLOCK_WORDS - 1) / BENCH_BLOCK_WORDS;
    }
    const uint8_t entry = (block + extra + 1) % logic.plan.block_count;
    logic_list[entry].read_addr_trig = 0;

    logic.trigger_position = unwrap(
        block * BENCH_BLOCK_WORDS + offset,
        logic.plan.block_count * BENCH_BLOCK_WORDS,
        logic_estimate());
    logic.end = logic.trigger_position + left + extra * BENCH_BLOCK_WORDS;
    logic.end_entry = entry;
    logic.triggered = true;
}

// Writes the program that waits for the trigger, and returns the instruction
// it starts at. The pins are read as bits counted from base; expected becomes
// what the program compares with.
static uint8_t trigger_assemble(const BenchHwLogic* plan, bool rising, uint8_t* base, uint32_t* expected) {
    uint16_t* code = logic.trigger_code;
    uint8_t length = 0;
    const int8_t edge = plan->trigger_edge_pin;
    const uint32_t others = plan->trigger_pins & ~(edge >= 0 ? 1u << edge : 0);
    *base = 0;
    *expected = 0;

    if(edge >= 0 && !others) {
        // One pin: catches every pulse of two clock cycles and more.
        code[length++] = pio_encode_wait_gpio(!rising, edge);
        code[length++] = pio_encode_wait_gpio(rising, edge);
        code[length++] = pio_encode_irq_set(true, 0);
        code[length] = pio_encode_jmp(length);
        length++;
        logic.trigger_program.length = length;
        return 0;
    }

    // Take all pins at once, then gather the ones that count, run by run.
    // With an edge the numbering starts after its pin, which makes that the
    // last one gathered and so bit 0 of the result.
    const uint32_t pins = others | (edge >= 0 ? 1u << edge : 0);
    const uint32_t levels =
        (plan->trigger_levels & others) | (edge >= 0 && rising ? 1u << edge : 0);
    if(edge >= 0) *base = (edge + 1) & 31;

    code[length++] = pio_encode_mov(pio_osr, pio_pins);
    uint8_t passed = 0; // bits already shifted out of OSR
    for(uint8_t bit = 0; bit < 32;) {
        if(!(pins & (1u << ((*base + bit) & 31)))) {
            bit++;
            continue;
        }
        uint8_t run = 0;
        uint32_t value = 0;
        while(bit + run < 32 && (pins & (1u << ((*base + bit + run) & 31)))) {
            if(levels & (1u << ((*base + bit + run) & 31))) value |= 1u << run;
            run++;
        }
        if(bit > passed) code[length++] = pio_encode_out(pio_null, bit - passed);
        code[length++] = pio_encode_in(pio_osr, run);
        *expected = (*expected << run) | value;
        passed = bit;
        bit += run;
    }
    code[length++] = pio_encode_mov(pio_x, pio_isr);
    code[length++] = pio_encode_mov(pio_isr, pio_null);
    const uint8_t compare = length++;
    code[length++] = pio_encode_irq_set(true, 0);
    code[length] = pio_encode_jmp(length);
    length++;
    if(edge < 0) {
        code[compare] = pio_encode_jmp_x_ne_y(0);
        logic.trigger_program.length = length;
        return 0;
    }

    // No match. If the edge pin had not changed yet, look again at once; if
    // it had, this edge came at the wrong moment, so wait for it to go back.
    code[compare] = pio_encode_jmp_x_ne_y(length);
    code[length++] = rising ? pio_encode_mov(pio_osr, pio_x) : pio_encode_mov_not(pio_osr, pio_x);
    code[length++] = pio_encode_out(pio_x, 1);
    code[length++] = pio_encode_jmp_not_x(0);
    const uint8_t start = length;
    code[length++] = pio_encode_wait_gpio(!rising, edge);
    code[length++] = pio_encode_jmp(0);
    logic.trigger_program.length = length;
    return start;
}

static bool trigger_start(const BenchHwLogic* plan) {
    const int8_t edge = plan->trigger_edge_pin;
    bool rising = false;
    if(edge >= 0) {
        rising = plan->trigger_pins & (1u << edge) ? plan->trigger_levels & (1u << edge) :
                                                     !gpio_get(edge); // either way
    }
    uint8_t base;
    uint32_t expected;
    const uint8_t start = trigger_assemble(plan, rising, &base, &expected);
    logic.trigger_program.instructions = logic.trigger_code;
    logic.trigger_program.origin = -1;
    if(!pio_take(
           &logic.trigger_program, &logic.trigger_pio, &logic.trigger_sm, &logic.trigger_offset)) {
        logic.trigger_sm = -1;
        return false;
    }

    PIO const pio = logic.trigger_pio;
    const uint sm = logic.trigger_sm;
    const uint offset = logic.trigger_offset;
    pio_sm_config config = pio_get_default_sm_config();
    sm_config_set_wrap(&config, offset, offset + logic.trigger_program.length - 1);
    sm_config_set_in_pins(&config, base);
    sm_config_set_in_shift(&config, false, false, 32);
    sm_config_set_out_shift(&config, true, false, 32);
    pio_sm_init(pio, sm, offset + start, &config);
    pio_sm_put(pio, sm, expected);
    pio_sm_exec(pio, sm, pio_encode_pull(false, false));
    pio_sm_exec(pio, sm, pio_encode_mov(pio_y, pio_osr));
    pio_sm_exec(pio, sm, pio_encode_mov(pio_isr, pio_null));

    const uint irq = pio == pio0 ? PIO0_IRQ_1 : PIO1_IRQ_1;
    pio_interrupt_clear(pio, sm);
    irq_add_shared_handler(irq, trigger_irq, PICO_SHARED_IRQ_HANDLER_DEFAULT_ORDER_PRIORITY);
    pio_set_irqn_source_enabled(pio, 1, pis_interrupt0 + sm, true);
    irq_set_enabled(irq, true);
    return true;
}

static void trigger_stop(void) {
    if(logic.trigger_sm < 0) return;
    pio_set_irqn_source_enabled(logic.trigger_pio, 1, pis_interrupt0 + logic.trigger_sm, false);
    irq_remove_handler(logic.trigger_pio == pio0 ? PIO0_IRQ_1 : PIO1_IRQ_1, trigger_irq);
    pio_give(
        &logic.trigger_program, logic.trigger_pio, logic.trigger_sm, logic.trigger_offset);
    logic.trigger_sm = -1;
}

static void logic_list_build(const BenchHwLogic* plan) {
    dma_channel_config config = dma_channel_get_default_config(logic.data);
    channel_config_set_transfer_data_size(&config, DMA_SIZE_32);
    channel_config_set_read_increment(&config, false);
    channel_config_set_write_increment(&config, true);
    channel_config_set_dreq(&config, pio_get_dreq(logic.pio, logic.sm, false));
    channel_config_set_high_priority(&config, true);
    channel_config_set_chain_to(&config, logic.control);
    const uint32_t next = channel_config_get_ctrl_value(&config);
    channel_config_set_chain_to(&config, logic.rewind);
    const uint32_t back = channel_config_get_ctrl_value(&config);

    memset(logic_list, 0, sizeof(logic_list));
    logic.end_entry = 0xFF;
    uint32_t left = plan->words;
    for(uint8_t i = 0; i < plan->block_count; i++) {
        uint32_t count = BENCH_BLOCK_WORDS;
        const bool last = plan->words && left <= count;
        if(last) count = left;
        logic_list[i] = (LogicEntry){
            .ctrl = i + 1 == plan->block_count && !last ? back : next,
            .write_addr = (uint32_t)plan->blocks[i],
            .transfer_count = count,
            .read_addr_trig = (uint32_t)&logic.pio->rxf[logic.sm],
        };
        left -= count;
        if(last) {
            // The one after it is all zero and starts nothing.
            logic.end_entry = i + 1;
            logic.end = plan->words;
            break;
        }
    }
}

BenchHwError bench_hw_logic_start(const BenchHwLogic* plan) {
    if(logic.active || plan->block_count > MAX_BLOCKS) return BenchHwBusy;
    memset(&logic, 0, sizeof(logic));
    logic.plan = *plan;
    logic.trigger_sm = -1;

    int* const channels[] = {&logic.data, &logic.control, &logic.rewind};
    if(!dma_claim((int**)channels, 3)) return BenchHwBusy;
    logic.instruction = pio_encode_in(pio_pins, plan->bits) | pio_encode_delay(plan->cycles - 1);
    if(!pio_take(sampler_program(), &logic.pio, &logic.sm, &logic.offset)) {
        dma_release((int[]){logic.data, logic.control, logic.rewind}, 3);
        return BenchHwBusy;
    }

    // Look, but do not touch: whoever drives a pin keeps driving it. Only an
    // input that was switched off, as for the ADC, has to come back on.
    for(uint8_t pin = 0; pin < NUM_BANK0_GPIOS; pin++) {
        if(plan->pins & (1u << pin)) gpio_set_input_enabled(pin, true);
    }

    pio_sm_config config = pio_get_default_sm_config();
    sm_config_set_wrap(&config, logic.offset, logic.offset);
    sm_config_set_in_pins(&config, plan->base_pin);
    sm_config_set_in_shift(&config, true, true, 32);
    sm_config_set_fifo_join(&config, PIO_FIFO_JOIN_RX);
    sm_config_set_clkdiv_int_frac(&config, plan->divider >> 8, plan->divider & 0xFF);
    pio_sm_init(logic.pio, logic.sm, logic.offset, &config);

    logic_list_build(plan);
    dma_channel_config rewind = dma_channel_get_default_config(logic.rewind);
    channel_config_set_read_increment(&rewind, false);
    channel_config_set_high_priority(&rewind, true);
    dma_channel_configure(
        logic.rewind,
        &rewind,
        &dma_hw->ch[logic.control].al3_read_addr_trig,
        &logic_list_start,
        1,
        false);
    dma_channel_config control = dma_channel_get_default_config(logic.control);
    channel_config_set_write_increment(&control, true);
    channel_config_set_ring(&control, true, 4); // around the four registers
    channel_config_set_high_priority(&control, true);
    logic.active = true;
    dma_channel_configure(
        logic.control, &control, &dma_hw->ch[logic.data].al3_ctrl, logic_list, 4, true);
    dma_channel_wait_for_finish_blocking(logic.control);

    if(plan->trigger && !trigger_start(plan)) {
        bench_hw_logic_stop();
        return BenchHwBusy;
    }

    logic.pio->fdebug = 1u << (PIO_FDEBUG_RXSTALL_LSB + logic.sm);
    logic.started_us = time_us_64();
    pio_sm_set_enabled(logic.pio, logic.sm, true);
    if(plan->trigger) {
        busy_wait_us_32(plan->trigger_after_us);
        pio_sm_set_enabled(logic.trigger_pio, logic.trigger_sm, true);
    }
    return BenchHwOk;
}

void bench_hw_logic_stop(void) {
    if(!logic.active) return;
    trigger_stop();
    logic.end = bench_hw_logic_position();
    logic.active = false;
    pio_give(sampler_program(), logic.pio, logic.sm, logic.offset);
    dma_release((int[]){logic.data, logic.control, logic.rewind}, 3);
}

// ---- analog --------------------------------------------------------------

BenchHwError bench_hw_adc_start(const BenchHwAdc* plan) {
    if(adc.active || plan->block_count > MAX_ADC_BLOCKS) return BenchHwBusy;
    memset(&adc, 0, sizeof(adc));
    adc.plan = *plan;
    int* const channels[] = {&adc.data, &adc.control};
    if(!dma_claim((int**)channels, 2)) return BenchHwBusy;

    adc_init();
    for(uint8_t i = 0; i < BENCH_ANALOG; i++) {
        if(plan->inputs & (1u << i)) adc_gpio_init(FIRST_ANALOG_PIN + i);
    }
    adc_select_input(__builtin_ctz(plan->inputs));
    const bool one = !(plan->inputs & (plan->inputs - 1));
    adc_set_round_robin(one ? 0 : plan->inputs);
    adc_fifo_setup(true, true, 1, false, false);
    adc_fifo_drain();
    // A conversion takes 96 cycles. The register holds the period less one;
    // zero is back to back.
    adc_hw->div = plan->divider <= ADC_CONVERSION_CYCLES * 256u ? 0 : plan->divider - 256u;

    uint8_t wrap_bits = 2;
    for(uint8_t i = 0; i < plan->block_count; i++) adc_list[i] = (uint32_t)plan->blocks[i];
    while((4u << (wrap_bits - 2)) < plan->block_count * 4u) wrap_bits++;

    dma_channel_config data = dma_channel_get_default_config(adc.data);
    channel_config_set_transfer_data_size(&data, DMA_SIZE_16);
    channel_config_set_read_increment(&data, false);
    channel_config_set_write_increment(&data, true);
    channel_config_set_dreq(&data, DREQ_ADC);
    channel_config_set_chain_to(&data, adc.control);
    dma_channel_configure(
        adc.data, &data, plan->blocks[0], &adc_hw->fifo, BENCH_BLOCK_WORDS * 2u, false);
    dma_channel_config control = dma_channel_get_default_config(adc.control);
    channel_config_set_ring(&control, false, wrap_bits);
    dma_channel_configure(
        adc.control, &control, &dma_hw->ch[adc.data].al2_write_addr_trig, adc_list, 1, true);
    dma_channel_wait_for_finish_blocking(adc.control);

    adc.active = true;
    adc_hw->fcs |= ADC_FCS_OVER_BITS;
    adc.started_us = time_us_64();
    adc_run(true);
    return BenchHwOk;
}

void bench_hw_adc_stop(void) {
    if(!adc.active) return;
    adc.active = false;
    adc_run(false);
    dma_release((int[]){adc.data, adc.control}, 2);
    while(!(adc_hw->cs & ADC_CS_READY_BITS)) tight_loop_contents();
    adc_set_round_robin(0);
    adc_fifo_setup(false, false, 0, false, false);
    adc_fifo_drain();
    adc_hw->div = 0;
}

uint64_t bench_hw_adc_position(void) {
    if(!adc.active) return 0;
    const uint32_t per_block = BENCH_BLOCK_WORDS * 2u;
    uint32_t place = 0;
    for(bool found = false; !found;) {
        const uint32_t next = dma_hw->ch[adc.control].read_addr;
        const uint32_t address = dma_hw->ch[adc.data].write_addr;
        if(dma_hw->ch[adc.control].read_addr != next) continue;
        const uint8_t block =
            ((next - (uint32_t)adc_list) / 4u + adc.plan.block_count - 1) % adc.plan.block_count;
        const uint32_t offset = (address - adc_list[block]) / 2u;
        if(offset > per_block) continue;
        place = block * per_block + offset;
        found = true;
    }
    const uint64_t passed = time_us_64() - adc.started_us;
    const uint32_t cycles = adc.plan.divider < ADC_CONVERSION_CYCLES * 256u ?
                                ADC_CONVERSION_CYCLES * 256u :
                                adc.plan.divider;
    const uint64_t estimate = passed * (BENCH_CLK_ADC_HZ / 1000000u) * 256u / cycles;
    return unwrap(place, adc.plan.block_count * per_block, estimate);
}

bool bench_hw_adc_active(void) {
    return adc.active;
}

bool bench_hw_adc_lost(void) {
    return adc.active && (adc_hw->fcs & ADC_FCS_OVER_BITS);
}
