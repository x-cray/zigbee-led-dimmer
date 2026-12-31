/* What the tests in ../cases need from the place they run in: here, the mocks. */
#include "port.h"

#include "dimmer.h"
#include "esp_err.h"
#include "mock.h"
#include "sdkconfig.h"

volatile int port_power_on_calls, port_power_off_calls;

static void on_power(bool powered)
{
    if (powered) {
        port_power_on_calls++;
    } else {
        port_power_off_calls++;
    }
}

void port_dimmer_start(void)
{
    /* Every host test starts from a reset, so the dimmer is set up each time. */
    dimmer_gpio_safe();
    ESP_ERROR_CHECK(dimmer_init(on_power));
    mock_wait_ms(0);
}

void port_wait_ms(uint32_t ms)
{
    mock_wait_ms(ms);
}

uint32_t port_pwm_duty(void)
{
    return mock_hw.pwm_duty;
}

int port_pin_level(int gpio)
{
    return mock_hw.pin_level[gpio];
}
