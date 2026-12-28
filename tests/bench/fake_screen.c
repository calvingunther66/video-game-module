// No desktop: only knows whether the big screen would be open.
#include "bench_live.h"
#include "fake_hw.h"

static bool screen;
void bench_live_screen(bool open) {
    screen = open;
}
bool fake_screen(void) {
    return screen;
}
