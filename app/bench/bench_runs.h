#pragma once
/*
 * A queue of runs in blocks of memory that need not be neighbours, and the
 * byte format runs have on the link to the Flipper.
 *
 * In memory a run is one 32-bit word: the value in bits 0-10 and the count in
 * bits 11-31. Longer runs take several words. Before the trigger the queue
 * drops its oldest samples, so it always ends with the pre-trigger history.
 */
#include "bench_types.h"

#define BENCH_BLOCK_WORDS 1024u
#define BENCH_BLOCK_SIZE  (BENCH_BLOCK_WORDS * 4u)

#define BENCH_RUN_COUNT_MAX ((1u << 21) - 1u)

typedef struct {
    uint32_t* const* blocks;
    uint32_t capacity; // words
    uint32_t head; // oldest
    uint32_t used;
    uint64_t samples; // in the queue
} BenchRuns;

void bench_runs_init(BenchRuns* runs, uint32_t* const* blocks, uint8_t block_count);
void bench_runs_clear(BenchRuns* runs);

// Appends count samples of one value, joining them to the last run when it
// has the same value. False, with nothing added, when they do not fit.
bool bench_runs_push(BenchRuns* runs, uint16_t value, uint32_t count);

// The run at position index, counted from the oldest.
bool bench_runs_get(const BenchRuns* runs, uint32_t index, BenchRun* run);
bool bench_runs_pop(BenchRuns* runs, BenchRun* run);

// Drops the oldest samples until at most keep are left.
void bench_runs_trim(BenchRuns* runs, uint64_t keep);

// Link format of a run: a little-endian u16 with the value in bits 0-10 and
// the count in bits 11-15. A count of 0 there means that the real count
// follows as a varint (7 bits a byte, low bits first, top bit = more).
#define BENCH_RUN_ENCODED_MAX 7
size_t bench_run_encode(const BenchRun* run, uint8_t* out);
// Returns the bytes used, or 0 for a truncated or invalid run.
size_t bench_run_decode(const uint8_t* in, size_t size, BenchRun* run);
