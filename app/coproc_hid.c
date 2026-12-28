#include "coproc_hid.h"
#include "usb_hid.h"

static inline uint16_t read_u16_le(const uint8_t* p) {
    return (uint16_t)(p[0] | (uint16_t)(p[1] << 8));
}

static bool run_record(uint8_t type, const uint8_t* payload, uint16_t len) {
    switch(type) {
    case CoprocHidCmdKeyPress:
        return len == 2 && usb_hid_key_press(read_u16_le(payload));
    case CoprocHidCmdKeyRelease:
        return len == 2 && usb_hid_key_release(read_u16_le(payload));
    case CoprocHidCmdMouseMove:
        return len == 2 && usb_hid_mouse_move((int8_t)payload[0], (int8_t)payload[1]);
    case CoprocHidCmdMouseButton:
        return len == 2 && usb_hid_mouse_click(payload[0], payload[1] != 0);
    case CoprocHidCmdMouseScroll:
        return len == 1 && usb_hid_mouse_scroll((int8_t)payload[0]);
    case CoprocHidCmdConsumerPress:
        return len == 2 && usb_hid_consumer(read_u16_le(payload));
    case CoprocHidCmdConsumerRelease:
        return len == 2 && usb_hid_consumer(0);
    case CoprocHidCmdReleaseAll:
        return len == 0 && usb_hid_release_all();
    case CoprocHidCmdStatus:
    case CoprocHidCmdLeds:
        return len == 0 && usb_hid_ready();
    default:
        return true; // not ours, skipped by its length
    }
}

// A failed record doesn't stop the ones after it: a missed key press must not
// leave the release behind it unsent. The failure shows in the status byte.
bool coproc_hid_run(
    const uint8_t* in,
    size_t in_size,
    uint8_t* out,
    size_t out_cap,
    size_t* out_size) {
    if(out_cap < 1) return false;
    bool all_ok = true;
    bool leds = false;
    size_t offset = 0;

    while(offset < in_size) {
        if(in_size - offset < 3) {
            all_ok = false;
            break;
        }
        const uint8_t type = in[offset];
        const uint16_t len = read_u16_le(in + offset + 1);
        offset += 3;
        if(len > in_size - offset) {
            all_ok = false;
            break;
        }
        if(type == CoprocHidCmdLeds) leds = true;
        if(!run_record(type, in + offset, len)) all_ok = false;
        offset += len;
    }

    // The result then says that the computer has it, and a script's delays
    // between jobs are the delays that the computer sees.
    if(in_size && !usb_hid_flush()) all_ok = false;

    out[0] = all_ok ? 0 : 1;
    *out_size = 1;
    if(leds && out_cap > 1) {
        out[1] = usb_hid_leds();
        *out_size = 2;
    }
    return true;
}
