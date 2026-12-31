/*
 * The tests in this folder run in two places: on the host against the mocked chip, and on
 * the board against the real one. These few functions are what differs between the two.
 */
#pragma once

#include <stdint.h>

/* The dimmer set up and the light off. On the board this sets the dimmer up once, at the
 * first call; on the host every test starts from a reset. */
void port_dimmer_start(void);

/* How often the dimmer has reported the BEC as switched on and off. */
extern volatile int port_power_on_calls, port_power_off_calls;

void     port_wait_ms(uint32_t ms); /* let the firmware's tasks run for this long */
uint32_t port_pwm_duty(void);       /* the duty the firmware set last, once the output has taken it */
int      port_pin_level(int gpio);  /* the level on an output pin */
