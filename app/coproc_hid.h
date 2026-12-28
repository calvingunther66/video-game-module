#pragma once
/*
 * COPROC_TASK_HID_INJECT: types and points through the VGM's own USB-C port.
 *
 * Job payload: records of [u8 type][u16 len LE][payload], back to back.
 * Result: one status byte, 0 when every record was carried out.
 * A record of a type that isn't known here is skipped by its length.
 * With a CoprocHidCmdLeds record in the job, a second byte has the computer's
 * keyboard lights.
 *
 * Must stay in sync with CoprocHidCmd in Flipware's
 * applications/services/coproc/coproc.h. The desktop sends the same records
 * the other way, as events, when a computer types into its viewer.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    CoprocHidCmdKeyPress = 0x01, // u16 LE HID keyboard usage
    CoprocHidCmdKeyRelease = 0x02, // u16 LE HID keyboard usage
    CoprocHidCmdMouseMove = 0x04, // i8 dx, i8 dy
    CoprocHidCmdMouseButton = 0x05, // u8 button (0 left, 1 right, 2 middle), u8 down
    CoprocHidCmdMouseScroll = 0x06, // i8 delta
    CoprocHidCmdConsumerPress = 0x07, // u16 LE HID consumer usage
    CoprocHidCmdReleaseAll = 0x08, // none
    CoprocHidCmdConsumerRelease = 0x09, // u16 LE HID consumer usage
    CoprocHidCmdStatus = 0x0A, // none; the job fails unless a computer has set the USB port up
    CoprocHidCmdLeds = 0x0B, // none; adds a byte to the result: bit 0 Num, 1 Caps, 2 Scroll Lock
} CoprocHidCmdType;

bool coproc_hid_run(
    const uint8_t* in,
    size_t in_size,
    uint8_t* out,
    size_t out_cap,
    size_t* out_size);
