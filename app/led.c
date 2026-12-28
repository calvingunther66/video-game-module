#include "led.h"
#include <hardware/gpio.h>

#define RED_PIN 24
#define GREEN_PIN 21
#define BLUE_PIN 25

static bool leds_active = true;
static uint32_t released_pins; // bit N: GPIO N belongs to the Flipper now

static void led_put(uint pin, bool on) {
    if(!leds_active || (released_pins & (1ul << pin))) return;
    gpio_put(pin, on ? 1 : 0);
}

void led_init(void) {
    gpio_init(RED_PIN);
    gpio_set_dir(RED_PIN, GPIO_OUT);
    gpio_put(RED_PIN, 1);

    gpio_init(BLUE_PIN);
    gpio_set_dir(BLUE_PIN, GPIO_OUT);
    gpio_put(BLUE_PIN, 0);

    gpio_init(GREEN_PIN);
    gpio_set_dir(GREEN_PIN, GPIO_OUT);
    gpio_put(GREEN_PIN, 0);
}

void led_blue(bool on) {
    led_put(BLUE_PIN, on);
}

void led_red(bool on) {
    led_put(RED_PIN, on);
}

void led_green(bool on) {
    led_put(GREEN_PIN, on);
}

void led_disable(void) {
    leds_active = false;
}

void led_release_pin(uint8_t pin) {
    released_pins |= 1ul << pin;
}
