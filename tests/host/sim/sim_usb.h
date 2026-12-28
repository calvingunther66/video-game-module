#pragma once
#include <stdbool.h>
extern bool sim_usb_plugged;
extern bool sim_viewer_connected; // a program has the "VGM Display" port open
void sim_usb_init(void);
