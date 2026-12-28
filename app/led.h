#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Init the leds, the red led will remain active
*/
void led_init(void);

void led_blue(bool on);

void led_red(bool on);

void led_green(bool on);

void led_disable(void);

/**
 * Leave this pin alone from now on, if it is one of the LED's
*/
void led_release_pin(uint8_t pin);

/**
 * Turn the LED off and its pins into inputs, so that they can be measured, and
 * back again. Pins that were released are not touched
*/
void led_lend(bool lent);

#ifdef __cplusplus
}
#endif