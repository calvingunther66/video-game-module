# Flipware firmware for the Video Game Module

![Video Game Module for Flipper Zero, powered by Raspberry Pi](https://cdn.flipper.net/video_game_module_preview_for_github.png)

The RP2040 firmware that goes with [Flipware](https://github.com/calvingunther66/Flipware),
a firmware for Flipper Zero. It does what the module's own firmware does, showing the Flipper's
screen over HDMI, and adds:

- **Coprocessor:** the Flipper can hand jobs to the module over the expansion link, and the module
  can send events back.
- **Bus expander:** the module's breakout pins (GPIO 16, 17 and 21 to 29) are usable from the Flipper:
  as inputs, outputs and analog inputs, and for PWM, I2C, SPI and a UART. 3.3 V only.
- **Keyboard and mouse:** the Flipper can type and point through the module's own USB-C port.
- **Bench:** the breakout pins as a logic analyzer for PulseView over USB-C, up to 126 MHz, and as an
  analyzer, slow scope and signal generator for the Flipper, and live on the big screen. 3.3 V only. See [docs/Bench.md](docs/Bench.md).
- **Desktop:** the Flipper's screen beside a file manager for its SD card and its apps, on HDMI and in
  a window on a computer, whose keyboard and mouse work it. See [docs/Desktop.md](docs/Desktop.md).

It also works on a Flipper with another firmware, as a screen mirror.

## Installing

Take the `.uf2` from a [Flipware release](https://github.com/calvingunther66/Flipware/releases) (or
from this repository's [releases](https://github.com/calvingunther66/video-game-module/releases)):

1. Hold the module's boot button and plug its USB-C port into a computer. A drive appears.
2. Copy the `.uf2` to that drive. The module restarts with the new firmware.

Or install it from the Flipper with the Video Game Module Tool app. `vgm info` in the Flipper's CLI
shows what the module runs.

## Building

Needed: CMake, Ninja or make, `arm-none-eabi-gcc` with newlib, `protoc`, and Python 3 with the
`protobuf` package. On Ubuntu 24.04:

```bash
sudo apt install cmake ninja-build gcc-arm-none-eabi libstdc++-arm-none-eabi-newlib \
    protobuf-compiler python3-protobuf
git clone https://github.com/calvingunther66/video-game-module.git
cd video-game-module
git submodule update --init --depth 1
git -C lib/pico_sdk submodule update --init --depth 1 lib/tinyusb
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5
cmake --build build    # build/app/flipware-vgm-<version>.uf2
```

## Tests

`tests/host/run.sh` runs the link, coprocessor and desktop code on your computer, with a script in
the place of the Flipper and of the computer on the USB port. `make -C tools/desktop_preview` draws
the desktop's screens and compares them with the pictures in `tools/desktop_preview/golden/`; after a
change that is meant to be seen, `make -C tools/desktop_preview golden` takes the new ones over.
`tests/bench/run.sh` and `tests/bench/rp2040/run.sh build/app/firmware.elf` test the logic analyzer,
the second one with the whole firmware in an emulator of the RP2040, where `tests/bus/run.sh` checks
the bus expander's signals. `tests/host/flipware.py` connects the simulated module to the real
Flipware, which runs in FlipperEmu.

## Working on it

- `flipware` is the branch to base work on and to open pull requests against.
- The link's protocol is documented in Flipware's
  [ExpansionModules.md](https://github.com/calvingunther66/Flipware/blob/dev/documentation/ExpansionModules.md).
  A change to it needs both firmwares: `app/coproc*.h` here and `applications/services/coproc/coproc.h` there.
- To add a coprocessor task, see the comment at the top of `app/coproc.h`.

### Releasing

1. Set the version in `VERSION` and merge that.
2. Tag the merge `v<version>` and push the tag. CI builds it and makes a draft release.
3. Check the draft, then publish it.
4. In Flipware, put the tag and the `.uf2`'s SHA-256 (from `SHA256SUMS`) in
   `.github/workflow_data/vgm_tag.txt`, so that the next Flipware release ships it.

## Credits and license

Based on the [Video Game Module firmware](https://github.com/flipperdevices/video-game-module) by
Flipper Devices Inc., MIT license (see [LICENSE](LICENSE)). The changes here are under the same license.

It includes, each under its own license:

| What | From | License |
|---|---|---|
| `lib/pico_sdk` (with TinyUSB, MIT) | [Raspberry Pi](https://github.com/raspberrypi/pico-sdk) | BSD-3-Clause |
| `lib/pico_dvi` | [Luke Wren](https://github.com/Wren6991/PicoDVI) | BSD-3-Clause |
| `lib/freertos_kernel` | [FreeRTOS](https://github.com/FreeRTOS/FreeRTOS-Kernel) | MIT |
| `lib/nanopb` | [Petteri Aimonen](https://github.com/nanopb/nanopb) | zlib |
| `assets/flipperzero-protobuf` | [Flipper Devices](https://github.com/flipperdevices/flipperzero-protobuf) | see there |
| `app/heatshrink` | [Atomic Object](https://github.com/atomicobject/heatshrink) | ISC |
| `app/expansion_protocol.h` | Flipper Devices | Unlicense |
