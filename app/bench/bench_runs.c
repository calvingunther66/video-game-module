#include "bench_runs.h"

#define VALUE_BITS 11
#define VALUE_MASK ((1u << VALUE_BITS) - 1u)

static uint32_t* word_at(const BenchRuns* runs, uint32_t index) {
    uint32_t position = runs->head + index;
    if(position >= runs->capacity) position -= runs->capacity;
    return &runs->blocks[position / BENCH_BLOCK_WORDS][position % BENCH_BLOCK_WORDS];
}

void bench_runs_init(BenchRuns* runs, uint32_t* const* blocks, uint8_t block_count) {
    runs->blocks = blocks;
    runs->capacity = block_count * BENCH_BLOCK_WORDS;
    bench_runs_clear(runs);
}

void bench_runs_clear(BenchRuns* runs) {
    runs->head = 0;
    runs->used = 0;
    runs->samples = 0;
}

bool bench_runs_push(BenchRuns* runs, uint16_t value, uint32_t count) {
    if(count == 0) return true;
    value &= VALUE_MASK;

    uint32_t* last = runs->used ? word_at(runs, runs->used - 1) : NULL;
    uint32_t join = 0;
    if(last && (*last & VALUE_MASK) == value) {
        const uint32_t room = BENCH_RUN_COUNT_MAX - (*last >> VALUE_BITS);
        join = count < room ? count : room;
    }

    uint32_t left = count - join;
    const uint32_t words = left / BENCH_RUN_COUNT_MAX + (left % BENCH_RUN_COUNT_MAX != 0);
    if(words > runs->capacity - runs->used) return false;

    if(join) *last += join << VALUE_BITS;
    while(left) {
        const uint32_t part = left < BENCH_RUN_COUNT_MAX ? left : BENCH_RUN_COUNT_MAX;
        *word_at(runs, runs->used++) = value | (part << VALUE_BITS);
        left -= part;
    }
    runs->samples += count;
    return true;
}

bool bench_runs_get(const BenchRuns* runs, uint32_t index, BenchRun* run) {
    if(index >= runs->used) return false;
    const uint32_t word = *word_at(runs, index);
    run->value = word & VALUE_MASK;
    run->count = word >> VALUE_BITS;
    return true;
}

bool bench_runs_pop(BenchRuns* runs, BenchRun* run) {
    if(!bench_runs_get(runs, 0, run)) return false;
    if(++runs->head == runs->capacity) runs->head = 0;
    runs->used--;
    runs->samples -= run->count;
    return true;
}

void bench_runs_trim(BenchRuns* runs, uint64_t keep) {
    while(runs->samples > keep) {
        const uint64_t excess = runs->samples - keep;
        uint32_t* oldest = word_at(runs, 0);
        const uint32_t count = *oldest >> VALUE_BITS;
        if(count > excess) {
            *oldest -= (uint32_t)excess << VALUE_BITS;
            runs->samples -= excess;
        } else {
            BenchRun dropped;
            bench_runs_pop(runs, &dropped);
        }
    }
}

size_t bench_run_encode(const BenchRun* run, uint8_t* out) {
    const bool is_short = run->count > 0 && run->count < 32;
    const uint16_t head = (run->value & VALUE_MASK) |
                          (uint16_t)((is_short ? run->count : 0) << VALUE_BITS);
    size_t size = 0;
    out[size++] = head & 0xFF;
    out[size++] = head >> 8;
    if(!is_short) {
        uint32_t count = run->count;
        do {
            uint8_t byte = count & 0x7F;
            count >>= 7;
            if(count) byte |= 0x80;
            out[size++] = byte;
        } while(count);
    }
    return size;
}

size_t bench_run_decode(const uint8_t* in, size_t size, BenchRun* run) {
    if(size < 2) return 0;
    const uint16_t head = in[0] | (in[1] << 8);
    run->value = head & VALUE_MASK;
    run->count = head >> VALUE_BITS;
    if(run->count) return 2;

    size_t used = 2;
    for(uint8_t shift = 0; shift < 35; shift += 7) {
        if(used >= size) return 0;
        const uint8_t byte = in[used++];
        if(shift == 28 && byte > 0x0F) return 0; // more than 32 bits
        run->count |= (uint32_t)(byte & 0x7F) << shift;
        if(!(byte & 0x80)) return run->count ? used : 0;
    }
    return 0;
}
