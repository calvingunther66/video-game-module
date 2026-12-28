#pragma once
/*
 * Coproc messages on the expansion link: putting chunks together, cutting
 * messages into chunks, and the hello. No RTOS or hardware in here, so
 * tests/host builds it as is.
 *
 * The wire format is documented in Flipware's documentation/ExpansionModules.md.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "expansion_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

// Must match COPROC_PROTOCOL_VERSION in Flipware's
// applications/services/coproc/coproc.h.
#define COPROC_PROTOCOL_VERSION 2

#define COPROC_TASK_HELLO 0xFF

// Hello feature bits
#define COPROC_FEATURE_EVENTS (1u << 0)
#define COPROC_FEATURE_WINDOW (1u << 1)

// Coproc chunks the Flipper may send us before we have confirmed them. Our
// receive buffer (EXPANSION_MODULE_BUFFER_SIZE in uart.c) holds 15 whole
// frames; this leaves room for what else may be under way.
#define COPROC_WINDOW 8

#define COPROC_HELLO_SIZE 16

typedef struct {
    uint8_t fw_major, fw_minor, fw_patch;
    uint32_t task_mask;
    uint16_t max_payload;
    uint32_t baud_rate;
} CoprocHello;

void coproc_hello_encode(uint8_t out[COPROC_HELLO_SIZE], const CoprocHello* hello);

// A message that is being put together from its chunks.
typedef struct {
    bool active;
    uint16_t job_id;
    uint8_t task_type;
    uint8_t window; // result chunks the Flipper takes unconfirmed, at least 1
    uint16_t chunk_next;
    size_t len;
} CoprocRx;

typedef enum {
    CoprocRxMore, // taken, more to come: confirm it
    CoprocRxDone, // the message is complete: confirm it and run the job
    CoprocRxIgnored, // not a job request: confirm it, nothing else to do
    CoprocRxRejected, // out of order or too big: refuse it, the message is dropped
} CoprocRxStatus;

CoprocRxStatus
    coproc_rx_feed(CoprocRx* rx, const ExpansionFrameCoproc* chunk, uint8_t* buffer, size_t capacity);

typedef struct {
    uint16_t job_id;
    uint8_t task_type;
    uint8_t flags; // ExpansionFrameCoprocFlagRequest (an event), ...FlagError
    const uint8_t* data;
    size_t size;
} CoprocMessage;

// How many chunks the message takes; an empty one still takes one.
uint16_t coproc_message_chunks(const CoprocMessage* message);
void coproc_message_chunk(const CoprocMessage* message, uint16_t seq, ExpansionFrame* frame);

#ifdef __cplusplus
}
#endif
