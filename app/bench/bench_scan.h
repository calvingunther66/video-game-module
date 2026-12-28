#pragma once
/*
 * Turns raw sample words from the capture ring into runs, and finds the
 * trigger on the way.
 */
#include "bench_runs.h"
#include "bench_window.h"

typedef enum {
    BenchScanSeek, // looking for the trigger, keeping the history before it
    BenchScanAccept, // taking samples until the total is reached
    BenchScanDone,
} BenchScanState;

typedef struct {
    const BenchWindow* window;
    BenchRuns* runs;
    BenchTrigger trigger;
    uint64_t pre; // samples to keep from before the trigger
    bool fill; // no trigger before there are that many
    uint64_t total; // samples to end up with, 0 = no limit
    BenchScanState state;

    uint64_t index; // samples looked at
    uint64_t trigger_index; // the sample the trigger fired on
    uint64_t accepted; // samples kept, history included
    uint32_t history; // of those, samples from before the trigger

    uint32_t skip; // samples to pass over at the start
    bool started;
    uint32_t raw; // of the current run
    uint16_t value;
    uint32_t pending; // samples of the current run not yet in the queue
} BenchScan;

// trigger may be NULL: every sample is then taken from the start. first_index
// is the number of the first sample fed, of which skip are passed over.
void bench_scan_init(
    BenchScan* scan,
    const BenchWindow* window,
    BenchRuns* runs,
    const BenchTrigger* trigger,
    uint64_t pre,
    uint64_t total,
    uint64_t first_index,
    uint32_t skip);

// Feeds count words. Returns how many were used: fewer when the queue is
// nearly full or the total was reached.
size_t bench_scan_feed(BenchScan* scan, const uint32_t* words, size_t count);

bool bench_trigger_match(const BenchTrigger* trigger, bool has_before, uint16_t before, uint16_t now);
