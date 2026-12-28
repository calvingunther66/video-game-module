# VGM Bench

The module's breakout pins as a logic analyzer, a slow oscilloscope and a signal generator: for
PulseView or `sigrok-cli` on a computer, and for the VGM Bench app on the Flipper.

> **3.3 V only.** The pins go straight to the RP2040, which is not 5 V tolerant. More than 3.6 V or
> less than -0.3 V on a pin can destroy the module. Put a level shifter or a divider in front of 5 V
> signals (Arduino Uno, most relays and older sensors), and connect the grounds first.

## Pins

| PulseView | D2 | D3 | D4 | D5 | D6 | D7 | D8 | D9 | D10 | D11 | D12 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| GPIO | 16 | 17 | 22 | 23 | 26 | 27 | 28 | 29 | 21 | 24 | 25 |

A0 to A3 are GPIO 26 to 29, the same pins as D6 to D9. D10 to D12 are also the module's status LED,
which goes dark while they are captured; its resistors and LEDs load the signal, so use them last.

The analyzer only looks. A pin that something else drives, for example the
[bus expander](../app/coproc_gpio.h), stays driven, so you can watch your own output.

## With PulseView

1. Plug the module's USB-C port into the computer. It shows up as three serial ports; the third is
   the analyzer ("VGM Logic" where the system shows names, on Linux `/dev/ttyACM2` when no other is
   there).
2. In PulseView, *Connect to Device*, driver *RaspberryPi PICO (raspberrypi-pico)*, interface
   *Serial Port* with that port at the default speed, then *Scan for devices*.
3. Turn off the channels you don't need: fewer channels allow higher rates and longer captures.

The driver is newer than the last release of libsigrok (0.5.2), and so than most packages: take a
nightly build of PulseView. On the command line:

```bash
sigrok-cli -d raspberrypi-pico:conn=/dev/ttyACM2 --scan
sigrok-cli -d raspberrypi-pico:conn=/dev/ttyACM2 -c samplerate=1000000 -C D2 --samples 100000 \
    -P uart:rx=D2:baudrate=115200 -A uart=rx-data
```

## What to expect

| | |
|---|---|
| Logic rate | 200 Hz to 126 MHz; 63 MHz when the pins are more than eight apart, as GPIO 16 and 26 are |
| Rates that are exact | 252 MHz divided by a whole number. Others are off by at most 0.1 %, and jitter by 4 ns |
| Analog | 12 bits, 0 to 3.3 V, 500 kHz shared between the inputs that are on. No protection and no scaling |
| Triggers | Level, rising, falling and either edge, on any channel, all at once |
| Memory | up to 80 KB; less while the desktop is busy |

- **Up to 4 MHz** a capture is packed as it comes. It goes on for as long as the computer takes the
  data, and a quiet line costs next to nothing.
- **Above that** a capture without a trigger is sent while it runs, and one that is longer than the
  memory works only if the signal is quiet enough for USB. With a trigger it has to fit in memory:
  about 550,000 samples of one channel, 270,000 of D2 and D3, 70,000 of D2 to D5 and 34,000 of all
  eleven.
- "Device buffer overrun" or a short capture means that the computer didn't take the data in time.
  Use a lower rate or fewer channels.
- The time that the trigger is at is exact to a sample up to 4 MHz. Above, the module finds it by
  looking at the samples around the moment its hardware saw it.

## With the Flipper

The VGM Bench app drives the module over the expansion link, with the jobs in
[bench_job.h](../app/bench/bench_job.h). On top of the analyzer it has:

- **Scope:** up to 500 kHz shared between GPIO 26 to 29, 12 bits, with a level trigger.
- **PWM and clocks:** 16 Hz and up on any pin but GPIO 24 and 25. The frequency is exact to
  1 in 2000 up to 100 kHz. GPIO 16 and 17 share a frequency, and so do 22 and 23, 26 and 27, 28 and 29.
- **Patterns:** any sequence of levels at up to 63 million steps a second, 4096 steps long, once or
  over and over. UART, I2C and SPI messages and the last capture are turned into one. I2C lines are
  only ever pulled low.

- **Big screen:** GPIO 16, 17, 22, 23 and 26 to 29 live on HDMI and in the USB viewer, in place of the
  desktop: ten divisions of 1 us to 100 ms, a rising or falling trigger, frequency and duty. The
  Flipper is the remote control. In the viewer, the arrow keys change time and pin, Enter the
  trigger, Space holds the picture and Esc closes it; a click chooses a pin, the wheel the time.
  It closes when the Flipper is taken off.

There is one analyzer. While PulseView captures, the app is told that it is in use, and the other way
round. The big screen waits for both. The generator can run in both cases, so PulseView can look at what the Flipper sends.

Before the generator drives a pin, make sure that nothing else does: two outputs against each other
can damage both.

## How it works

`app/bench/` has no parts of sigrok or of other analyzers in it. The protocol of the
`raspberrypi-pico` driver is written down in [bench_sigrok.h](../app/bench/bench_sigrok.h).

| File | |
|---|---|
| `bench_hw_rp2040.c` | PIO samples the pins, chained DMA channels fill a ring of 4 KB blocks, a second state machine watches for the trigger |
| `bench_window.c`, `bench_scan.c`, `bench_runs.c` | Raw samples to runs of equal values, and the search for the trigger |
| `bench_engine.c` | One capture from start to end |
| `bench_sigrok.c` | The serial protocol |
| `bench_job.c` | The Flipper's jobs |
| `bench_scope.c` | The scope: the newest stretch of samples that starts at a trigger |
| `bench_synth.c`, `bench_pattern.c`, `bench_gen_rp2040.c` | The generator: messages to runs, runs to steps, and a state machine that plays them |
| `bench_live.c`, `bench_screen.c` | The big screen: one capture after another as pictures, and how they look |
| `bench.c` | Tasks, memory and USB |

PicoDVI needs the chip at 252 MHz, uses six DMA channels and three state machines of PIO 0, and
reads its picture from the same RAM. A capture takes three more DMA channels, up to two state
machines on either PIO, and two DMA channels for the ADC, all of which it gives back. A pattern takes
two DMA channels and a state machine, so logic, analog inputs and a pattern don't all fit at once.

## Tests

| | |
|---|---|
| `tests/bench/run.sh` | The portable part, on the computer |
| `tests/host/run.sh link test_bench` | The jobs over the simulated link |
| `tests/host/run.sh desktop test_pins_on_the_big_screen` | The big screen on the simulated module |
| `tests/host/flipware_bench.py` | The app of the real Flipware in FlipperEmu with the simulated module: capture, generator, scope and big screen |
| `tests/bench/rp2040/run.sh firmware.elf` | The capture hardware, the generator, the scope, the big screen and the whole firmware, in an emulator of the RP2040. Needs Node.js |
| `tests/bench/sim.sh` | A pretend module on a pseudo-terminal, to try `sigrok-cli` with |
