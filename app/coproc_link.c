#include "coproc_link.h"

#include <string.h>

void coproc_hello_encode(uint8_t out[COPROC_HELLO_SIZE], const CoprocHello* hello) {
    out[0] = COPROC_PROTOCOL_VERSION;
    out[1] = hello->fw_major;
    out[2] = hello->fw_minor;
    out[3] = hello->fw_patch;
    for(int i = 0; i < 4; i++) out[4 + i] = (uint8_t)(hello->task_mask >> (8 * i));
    out[8] = (uint8_t)hello->max_payload;
    out[9] = (uint8_t)(hello->max_payload >> 8);
    out[10] = COPROC_WINDOW;
    out[11] = COPROC_FEATURE_EVENTS | COPROC_FEATURE_WINDOW;
    for(int i = 0; i < 4; i++) out[12 + i] = (uint8_t)(hello->baud_rate >> (8 * i));
}

CoprocRxStatus coproc_rx_feed(
    CoprocRx* rx,
    const ExpansionFrameCoproc* chunk,
    uint8_t* buffer,
    size_t capacity) {
    if(!(chunk->flags & ExpansionFrameCoprocFlagRequest)) return CoprocRxIgnored;

    if(chunk->flags & ExpansionFrameCoprocFlagFirst) {
        const uint8_t window = chunk->flags >> EXPANSION_PROTOCOL_COPROC_WINDOW_SHIFT;
        *rx = (CoprocRx){
            .active = true,
            .job_id = chunk->job_id,
            .task_type = chunk->task_type,
            .window = window ? window : 1,
        };
    }

    if(!rx->active || chunk->job_id != rx->job_id || chunk->chunk_seq != rx->chunk_next ||
       chunk->payload_len > capacity - rx->len) {
        rx->active = false;
        return CoprocRxRejected;
    }

    memcpy(buffer + rx->len, chunk->payload, chunk->payload_len);
    rx->len += chunk->payload_len;
    rx->chunk_next++;

    if(!(chunk->flags & ExpansionFrameCoprocFlagLast)) return CoprocRxMore;
    rx->active = false;
    return CoprocRxDone;
}

uint16_t coproc_message_chunks(const CoprocMessage* message) {
    if(message->size == 0) return 1;
    return (uint16_t)((message->size + EXPANSION_PROTOCOL_COPROC_MAX_PAYLOAD_SIZE - 1) /
                      EXPANSION_PROTOCOL_COPROC_MAX_PAYLOAD_SIZE);
}

void coproc_message_chunk(const CoprocMessage* message, uint16_t seq, ExpansionFrame* frame) {
    const uint16_t total = coproc_message_chunks(message);
    const size_t offset = (size_t)seq * EXPANSION_PROTOCOL_COPROC_MAX_PAYLOAD_SIZE;
    size_t len = message->size - offset;
    if(len > EXPANSION_PROTOCOL_COPROC_MAX_PAYLOAD_SIZE)
        len = EXPANSION_PROTOCOL_COPROC_MAX_PAYLOAD_SIZE;

    uint8_t flags = message->flags;
    if(seq == 0) flags |= ExpansionFrameCoprocFlagFirst;
    if(seq + 1 == total) flags |= ExpansionFrameCoprocFlagLast;

    frame->header.type = ExpansionFrameTypeCoproc;
    ExpansionFrameCoproc* chunk = &frame->content.coproc;
    chunk->job_id = message->job_id;
    chunk->task_type = message->task_type;
    chunk->flags = flags;
    chunk->chunk_seq = seq;
    chunk->chunk_total = total;
    chunk->payload_len = (uint8_t)len;
    if(len) memcpy(chunk->payload, message->data + offset, len);
}
