#include "bench_scan.h"

#include <string.h>

void bench_scan_init(
    BenchScan* scan,
    const BenchWindow* window,
    BenchRuns* runs,
    const BenchTrigger* trigger,
    uint64_t pre,
    uint64_t total,
    uint64_t first_index,
    uint32_t skip) {
    memset(scan, 0, sizeof(*scan));
    scan->window = window;
    scan->runs = runs;
    scan->pre = pre;
    scan->total = total;
    scan->index = first_index;
    scan->skip = skip;
    if(trigger && bench_trigger_is_set(trigger)) {
        scan->trigger = *trigger;
        scan->state = BenchScanSeek;
    } else {
        scan->state = BenchScanAccept;
        scan->trigger_index = first_index + skip;
    }
}

bool bench_trigger_match(
    const BenchTrigger* trigger,
    bool has_before,
    uint16_t before,
    uint16_t now) {
    if((now & trigger->level_mask) != (trigger->level_value & trigger->level_mask)) return false;
    if(!bench_trigger_edges(trigger)) return true;
    if(!has_before) return false;
    const uint16_t rose = now & ~before;
    const uint16_t fell = before & ~now;
    return (rose & trigger->rising) == trigger->rising &&
           (fell & trigger->falling) == trigger->falling &&
           ((rose | fell) & trigger->any_edge) == trigger->any_edge;
}

// Room for the pending samples and this many runs more. History makes its own.
static bool scan_has_room(const BenchScan* scan, uint32_t more) {
    if(scan->state == BenchScanSeek) return true;
    const uint32_t needed = scan->pending / BENCH_RUN_COUNT_MAX + 1 + more;
    return scan->runs->capacity - scan->runs->used >= needed;
}

// Moves the pending samples of the current run into the queue.
static void scan_flush(BenchScan* scan) {
    uint32_t count = scan->pending;
    scan->pending = 0;
    if(count == 0 || scan->state == BenchScanDone) return;

    if(scan->state == BenchScanSeek) {
        if(scan->pre == 0) return;
        if(count > scan->pre) count = scan->pre;
        // History may be too busy to keep all of it: the oldest goes.
        BenchRun dropped;
        while(!bench_runs_push(scan->runs, scan->value, count)) {
            if(!bench_runs_pop(scan->runs, &dropped)) return;
        }
        bench_runs_trim(scan->runs, scan->pre);
        return;
    }

    if(scan->total) {
        const uint64_t left = scan->total - scan->accepted;
        if(count > left) count = left;
    }
    // bench_scan_feed() only starts a word when all its runs fit.
    bench_runs_push(scan->runs, scan->value, count);
    scan->accepted += count;
    if(scan->total && scan->accepted >= scan->total) scan->state = BenchScanDone;
}

static void scan_fire(BenchScan* scan) {
    bench_runs_trim(scan->runs, scan->pre);
    scan->history = scan->runs->samples;
    scan->accepted = scan->runs->samples;
    scan->trigger_index = scan->index;
    scan->state = BenchScanAccept;
    if(scan->total && scan->accepted >= scan->total) scan->state = BenchScanDone;
}

size_t bench_scan_feed(BenchScan* scan, const uint32_t* words, size_t count) {
    const uint8_t bits = scan->window->bits;
    const uint32_t mask = (1u << bits) - 1u;
    const uint32_t repeat = 0xFFFFFFFFu / mask;
    const uint32_t per_word = 32u / bits;

    size_t used = 0;
    uint32_t same = scan->started ? scan->raw * repeat : 0;
    while(used < count && scan->state != BenchScanDone) {
        uint32_t word = words[used];

        // Nothing changed in the whole word: by far the usual case.
        if(scan->started && word == same && !scan->skip) {
            scan->pending += per_word;
            scan->index += per_word;
            used++;
            // Keep the count well inside 32 bits, and notice the total.
            if(scan->pending >= 0x40000000u ||
               (scan->total && scan->state == BenchScanAccept &&
                scan->pending >= scan->total - scan->accepted)) {
                if(!scan_has_room(scan, 0)) break;
                scan_flush(scan);
            }
            continue;
        }

        if(!scan_has_room(scan, per_word)) break;
        used++;

        uint32_t left = per_word;
        if(scan->skip) {
            const uint32_t skip = scan->skip < left ? scan->skip : left;
            scan->skip -= skip;
            scan->index += skip;
            left -= skip;
            if(left == 0) continue;
            word >>= skip * bits;
        }

        for(; left; left--, word >>= bits) {
            const uint32_t raw = word & mask;
            if(scan->started && raw == scan->raw) {
                scan->pending++;
                scan->index++;
                continue;
            }
            const uint16_t value = bench_window_map(scan->window, raw);
            scan->raw = raw;
            if(!scan->started || value != scan->value) {
                scan_flush(scan);
                if(scan->state == BenchScanSeek && (!scan->fill || scan->index >= scan->pre) &&
                   bench_trigger_match(&scan->trigger, scan->started, scan->value, value)) {
                    scan_fire(scan);
                }
                if(scan->state == BenchScanDone) return used;
                scan->started = true;
                scan->value = value;
            }
            scan->pending++;
            scan->index++;
        }
        same = scan->raw * repeat;
    }
    // Hand over what there is, so that a slow or quiet capture still shows.
    if(scan_has_room(scan, 0)) scan_flush(scan);
    return used;
}
