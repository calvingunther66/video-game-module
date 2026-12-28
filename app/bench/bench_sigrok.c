#include "bench_sigrok.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// 3.3 V over 4096 steps, in uV
#define ANALOG_SCALE_UV 806
#define ANALOG_BYTES    2 // 7 bits each, so all 12 bits fit
#define PIN_NAME_OFFSET 2 // PulseView calls the first channel D2

// The longest a run, a slice and a value can get in one go
#define ENCODE_RESERVE 16u

static void forget_settings(BenchSigrok* server) {
    server->channels = 0;
    server->analog = 0;
    server->rate = 0;
    server->samples = 0;
    server->pre = 0;
    memset(&server->trigger, 0, sizeof(server->trigger));
}

static void stop(BenchSigrok* server) {
    if(server->streaming) bench_engine_reset();
    server->streaming = false;
}

void bench_sigrok_init(BenchSigrok* server) {
    memset(server, 0, sizeof(*server));
}

void bench_sigrok_disconnect(BenchSigrok* server) {
    stop(server);
    bench_sigrok_init(server);
}

bool bench_sigrok_is_streaming(const BenchSigrok* server) {
    return server->streaming;
}

static void reply(BenchSigrok* server, const char* text) {
    const size_t size = strlen(text);
    if(server->reply_length + size > sizeof(server->reply)) return;
    memcpy(server->reply + server->reply_length, text, size);
    server->reply_length += size;
}

static bool parse_number(const char* text, uint32_t* number) {
    if(*text < '0' || *text > '9') return false;
    char* end;
    const unsigned long long value = strtoull(text, &end, 10);
    if(*end || value > UINT32_MAX) return false;
    *number = value;
    return true;
}

// "<0|1><channel>"
static bool parse_enable(const char* text, uint8_t count, uint16_t* mask) {
    uint32_t channel;
    if((text[0] != '0' && text[0] != '1') || !parse_number(text + 1, &channel)) return false;
    if(channel >= count) return false;
    if(text[0] == '1') {
        *mask |= 1u << channel;
    } else {
        *mask &= ~(1u << channel);
    }
    return true;
}

static bool parse_trigger(BenchTrigger* trigger, const char* text) {
    uint32_t pin;
    if(!text[0] || !parse_number(text + 1, &pin)) return false;
    if(pin < PIN_NAME_OFFSET || pin >= BENCH_CHANNELS + PIN_NAME_OFFSET) return false;
    const uint16_t bit = 1u << (pin - PIN_NAME_OFFSET);
    switch(text[0]) {
    case '0':
        trigger->level_mask |= bit;
        trigger->level_value &= ~bit;
        return true;
    case '1':
        trigger->level_mask |= bit;
        trigger->level_value |= bit;
        return true;
    case '2':
        trigger->rising |= bit;
        return true;
    case '3':
        trigger->falling |= bit;
        return true;
    case '4':
        trigger->any_edge |= bit;
        return true;
    default:
        return false;
    }
}

static uint8_t slice_size(uint16_t channels, uint8_t analog) {
    uint8_t size = 0;
    for(uint8_t i = 0; i < BENCH_CHANNELS; i += 7) {
        if((channels >> i) & 0x7F) size++;
    }
    for(; analog; analog &= analog - 1) size += ANALOG_BYTES;
    return size;
}

static void start(BenchSigrok* server, bool triggered) {
    stop(server);
    BenchConfig config = {
        .channels = server->channels,
        .analog = server->analog,
        .rate = server->rate,
        .samples = server->samples,
    };
    if(triggered) {
        config.trigger = server->trigger;
        config.pre = server->pre;
    }
    server->have_last = false;
    server->repeats = 0;
    server->bytes = 0;
    server->compact = !server->analog && !(server->channels & ~0xFu);
    server->slice_size = slice_size(server->channels, server->analog);
    const bool ok = !bench_engine_is_active() && bench_engine_start(&config) == BenchErrorNone;
    server->streaming = ok;
    if(!ok) reply(server, "!");
    memset(&server->trigger, 0, sizeof(server->trigger));
    server->pre = 0;
}

static void check_rate(BenchSigrok* server, const char* text) {
    if(!parse_number(text, &server->rate)) return;
    // The driver logs what follows the failure, and it must stay below 30
    // characters.
    if(bench_engine_is_active()) {
        reply(server, "!Bench is in use on Flipper");
    } else if(!bench_engine_real_rate(server->channels, server->analog, server->rate)) {
        reply(server, server->analog ? "!Too fast, turn off A inputs" : "!Rate not possible");
    } else {
        reply(server, "*");
    }
}

static void command(BenchSigrok* server) {
    server->line[server->line_length] = '\0';
    const char* argument = &server->line[1];
    char text[24];
    uint16_t mask;
    uint32_t number;

    switch(server->line[0]) {
    case 'i':
        forget_settings(server);
        snprintf(
            text, sizeof(text), "SRPICO,A%02d%dD%02d,02", BENCH_ANALOG, ANALOG_BYTES, BENCH_CHANNELS);
        reply(server, text);
        break;
    case 'a':
        if(parse_number(argument, &number) && number < BENCH_ANALOG) {
            snprintf(text, sizeof(text), "%dx0", ANALOG_SCALE_UV);
            reply(server, text);
        }
        break;
    case 'A':
        mask = server->analog;
        if(parse_enable(argument, BENCH_ANALOG, &mask)) {
            server->analog = mask;
            reply(server, "*");
        }
        break;
    case 'D':
        if(parse_enable(argument, BENCH_CHANNELS, &server->channels)) reply(server, "*");
        break;
    case 'L':
        if(parse_number(argument, &number)) {
            server->samples = number;
            reply(server, "*");
        }
        break;
    case 'R':
        check_rate(server, argument);
        break;
    case 't':
        if(parse_trigger(&server->trigger, argument)) reply(server, "*");
        break;
    case 'p':
        if(parse_number(argument, &number)) {
            server->pre = number;
            reply(server, "*");
        }
        break;
    case 'F':
        start(server, false);
        break;
    case 'C':
        start(server, true);
        break;
    default:
        break;
    }
}

void bench_sigrok_receive(BenchSigrok* server, const uint8_t* data, size_t size) {
    for(size_t i = 0; i < size; i++) {
        const uint8_t byte = data[i];
        if(byte == '*') {
            stop(server);
            forget_settings(server);
            server->line_length = 0;
            server->reply_length = server->reply_sent = 0;
        } else if(byte == '+') {
            // Ends the capture; what was not sent yet is dropped.
            if(server->streaming) {
                char text[16];
                snprintf(text, sizeof(text), "$%lu+", (unsigned long)server->bytes);
                stop(server);
                reply(server, text);
            }
            server->line_length = 0;
        } else if(byte == '\n' || byte == '\r') {
            if(server->line_length && server->line_length < sizeof(server->line)) {
                command(server);
            }
            server->line_length = 0;
        } else if(server->line_length < sizeof(server->line)) {
            // A line that is too long stays at the limit and is ignored.
            server->line[server->line_length] = byte;
            server->line_length++;
        }
    }
}

// Writes the repeats that are certain not to be needed in the next byte.
static size_t put_repeats(BenchSigrok* server, uint8_t* data, size_t room, bool all) {
    size_t used = 0;
    while(used < room && server->repeats) {
        uint32_t step;
        uint8_t byte;
        if(server->compact) {
            if(server->repeats >= 8) {
                step = server->repeats >= 640 ? 80 : server->repeats / 8;
                byte = 47 + step;
                step *= 8;
            } else if(all) {
                // 0-6 repeats and the value itself once more
                step = server->repeats;
                byte = 0x80 | ((step - 1) << 4) | server->last[0];
            } else {
                break;
            }
        } else if(server->repeats >= 64) {
            step = server->repeats >= 1568 ? 49 : server->repeats / 32;
            byte = 78 + step;
            step *= 32;
        } else {
            step = server->repeats > 32 ? 32 : server->repeats;
            byte = 47 + step;
        }
        data[used++] = byte;
        server->repeats -= step;
    }
    return used;
}

static size_t put_run(
    BenchSigrok* server,
    const BenchRun* run,
    const uint16_t* analog,
    uint8_t* data,
    size_t room) {
    uint8_t next[sizeof(server->last)];
    uint8_t size = 0;
    if(server->compact) {
        next[size++] = run->value & 0xF;
    } else {
        for(uint8_t i = 0; i < BENCH_CHANNELS; i += 7) {
            if((server->channels >> i) & 0x7F) next[size++] = 0x80 | ((run->value >> i) & 0x7F);
        }
        uint8_t input = 0;
        for(uint8_t mask = server->analog; mask && input < BENCH_ANALOG; mask &= mask - 1, input++) {
            next[size++] = 0x80 | (analog[input] & 0x7F);
            next[size++] = 0x80 | (analog[input] >> 7);
        }
    }

    if(server->have_last && memcmp(next, server->last, size) == 0) {
        server->repeats += run->count;
        return 0;
    }
    size_t used = put_repeats(server, data, room, false);
    if(server->compact) {
        data[used++] = 0x80 | (server->repeats << 4) | next[0];
        server->repeats = 0;
    } else {
        memcpy(&data[used], next, size);
        used += size;
    }
    memcpy(server->last, next, size);
    server->have_last = true;
    server->repeats = run->count - 1;
    return used;
}

static size_t stream(BenchSigrok* server, uint8_t* data, size_t size) {
    size_t used = 0;
    // Bulk repeats first, so that at most a few bytes stay before a new value.
    while(size - used > ENCODE_RESERVE) {
        if(server->repeats >= 640) {
            used += put_repeats(server, data + used, size - used - ENCODE_RESERVE, false);
            continue;
        }
        BenchRun run = {0};
        uint16_t analog[BENCH_ANALOG] = {0};
        const BenchRead got = bench_engine_read(&run, analog);
        if(got == BenchReadRun) {
            used += put_run(server, &run, analog, data + used, size - used);
            continue;
        }
        if(got == BenchReadWait) {
            // Keep the picture moving on a quiet line.
            if(server->repeats >= 64) {
                used += put_repeats(server, data + used, size - used, false);
            }
            break;
        }

        // The end. The byte count goes out as a reply, after the data.
        used += put_repeats(server, data + used, size - used, true);
        if(server->repeats) break;
        BenchStatus status;
        bench_engine_status(&status);
        server->bytes += used;
        char text[16];
        if(status.state == BenchStateFailed) {
            strcpy(text, "!");
        } else {
            snprintf(text, sizeof(text), "$%lu+", (unsigned long)server->bytes);
        }
        stop(server);
        reply(server, text);
        return used;
    }
    server->bytes += used;
    return used;
}

size_t bench_sigrok_transmit(BenchSigrok* server, uint8_t* data, size_t size) {
    size_t used = 0;
    while(server->reply_sent < server->reply_length && used < size) {
        data[used++] = server->reply[server->reply_sent++];
    }
    if(used) {
        if(server->reply_sent == server->reply_length) {
            server->reply_sent = server->reply_length = 0;
        }
        return used;
    }
    return server->streaming ? stream(server, data, size) : 0;
}
