#pragma once
#include <stdbool.h>
#include <stdint.h>

#include <flipperzero-protobuf/flipper.pb.h>

void uart_protocol_init(void);

/*
 * The RPC session with the Flipper, for the rest of the firmware: messages of
 * ours go out in between the screen frames that the Flipper streams to us, and
 * everything it sends comes to the listener.
 */

/*
 * Queues a request. The message is malloc'd, and so are its pointer fields;
 * from here on it belongs to the link, whatever the outcome. Never blocks.
 * Returns the command ID that the answer will carry, or 0 if the link is down
 * or the queue is full. Callable from any task.
 */
uint32_t uart_link_send(PB_Main* message);

/* The listener runs on the UART task: take what you need and return quickly. */
typedef struct {
    /* The screen stream has started, or the link is lost. flipware: the
     * Flipper runs Flipware, as opposed to a firmware that doesn't know the
     * coprocessor (nor the RPC messages that Flipware adds). */
    void (*on_state)(bool up, bool flipware);
    /* An answer (command_id is ours) or something unasked (command_id 0: a
     * screen frame, a status). Valid during the call only. */
    void (*on_message)(const PB_Main* message);
    /* The module's own picture, before there is a screen stream. */
    void (*on_picture)(const uint8_t* data);
} LinkListener;

/* Before the scheduler starts. */
void uart_link_set_listener(const LinkListener* listener);
