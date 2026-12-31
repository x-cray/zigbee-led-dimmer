/*
 * Mock of the chip's peripherals: GPIO, the LEDC PWM, the ADC behind the battery divider,
 * the USB serial port's host detection, power management locks, deep sleep and NVS.
 */
#include "mock.h"

#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/usb_serial_jtag.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "nvs_flash.h"

#define DIVIDER_X10000   110000   /* 1 MΩ over 100 kΩ: the pin sees 1/11 of the pack */
#define PIN_MAX_MV       3300
#define PWM_CLOCK_HZ     80000000 /* the PLL clock the firmware picks for the LEDC timer */
#define USB_DROPOUT_MS   10
#define ESP_ERR_NOT_SUPPORTED 0x106

mock_hw_t mock_hw;

/* ---- RTC memory ----------------------------------------------------------
 * Variables marked RTC_DATA_ATTR sit in a section of their own. Its content at program
 * start is what the chip loads at a reset; a wake-up from deep sleep leaves it alone. */
#ifdef __APPLE__
extern char rtc_start[] __asm("section$start$__DATA$mock_rtc");
extern char rtc_end[] __asm("section$end$__DATA$mock_rtc");
#else
extern char __start_mock_rtc[] __attribute__((weak));
extern char __stop_mock_rtc[] __attribute__((weak));
#define rtc_start __start_mock_rtc
#define rtc_end   __stop_mock_rtc
#endif

static char *s_rtc_image;

/* The section is copied as a whole, gaps between its variables included. With the
 * compiler's address sanitiser those gaps are guarded, so this is a plain loop that the
 * sanitiser leaves alone, and not memcpy(). */
__attribute__((no_sanitize("address"))) static void rtc_copy(char *to, const char *from, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        ((volatile char *)to)[i] = ((const volatile char *)from)[i];
    }
}

static __attribute__((constructor)) void rtc_keep_image(void)
{
    const size_t size = (size_t)(rtc_end - rtc_start);
    if (size) {
        s_rtc_image = malloc(size);
        rtc_copy(s_rtc_image, rtc_start, size);
    }
}

/* ---- Traces -------------------------------------------------------------- */

typedef struct {
    int64_t  ms;
    uint32_t duty;
} pwm_point_t;

typedef struct {
    int64_t ms;
    int     pin;
    int     level;
} pin_point_t;

static pwm_point_t *s_pwm;
static int          s_pwm_count, s_pwm_room;
static pin_point_t *s_pin;
static int          s_pin_count, s_pin_room;
static uint32_t     s_pwm_pending;
static uint32_t     s_random;

static void pwm_apply(uint32_t duty)
{
    if (duty == mock_hw.pwm_duty) {
        return;
    }
    mock_hw.pwm_duty = duty;
    if (s_pwm_count == s_pwm_room) {
        s_pwm_room = s_pwm_room ? s_pwm_room * 2 : 1024;
        s_pwm      = realloc(s_pwm, (size_t)s_pwm_room * sizeof(*s_pwm));
    }
    s_pwm[s_pwm_count++] = (pwm_point_t){mock_now_ms(), duty};
}

uint32_t mock_pwm_at_ms(int64_t at_ms)
{
    uint32_t duty = 0;
    for (int i = 0; i < s_pwm_count && s_pwm[i].ms <= at_ms; i++) {
        duty = s_pwm[i].duty;
    }
    return duty;
}

uint32_t mock_pwm_peak(int64_t from_ms, int64_t to_ms)
{
    uint32_t peak = mock_pwm_at_ms(from_ms);
    for (int i = 0; i < s_pwm_count; i++) {
        if (s_pwm[i].ms >= from_ms && s_pwm[i].ms <= to_ms && s_pwm[i].duty > peak) {
            peak = s_pwm[i].duty;
        }
    }
    return peak;
}

uint32_t mock_pwm_lowest(int64_t from_ms, int64_t to_ms)
{
    uint32_t lowest = mock_pwm_at_ms(from_ms);
    for (int i = 0; i < s_pwm_count; i++) {
        if (s_pwm[i].ms >= from_ms && s_pwm[i].ms <= to_ms && s_pwm[i].duty < lowest) {
            lowest = s_pwm[i].duty;
        }
    }
    return lowest;
}

int mock_pwm_changes(void)
{
    return s_pwm_count;
}

static void pad_set(int pin, int level)
{
    if (mock_hw.pin_level[pin] == level) {
        return;
    }
    mock_hw.pin_level[pin] = level;
    if (s_pin_count == s_pin_room) {
        s_pin_room = s_pin_room ? s_pin_room * 2 : 64;
        s_pin      = realloc(s_pin, (size_t)s_pin_room * sizeof(*s_pin));
    }
    s_pin[s_pin_count++] = (pin_point_t){mock_now_ms(), pin, level};
}

int64_t mock_pin_ms(int pin, int level)
{
    for (int i = s_pin_count - 1; i >= 0; i--) {
        if (s_pin[i].pin == pin && s_pin[i].level == level) {
            return s_pin[i].ms;
        }
    }
    return -1;
}

/* A pad that nothing drives is low: the board has pull-downs on the two gate pins. */
static void pad_follow_driver(int pin)
{
    if (!mock_hw.pin_hold[pin]) {
        pad_set(pin, mock_hw.pin_output[pin] ? mock_hw.pin_driver[pin] : 0);
    }
}

/* ---- Boot ---------------------------------------------------------------- */

void mock_hw_boot(mock_boot_t how)
{
    for (int pin = 0; pin < MOCK_PINS; pin++) {
        mock_hw.pin_output[pin] = false;
        mock_hw.pin_driver[pin] = 0;
        if (how == MOCK_BOOT_POWER_ON) {
            mock_hw.pin_hold[pin]  = false;
            mock_hw.pin_level[pin] = 0;
        }
        pad_follow_driver(pin);
    }
    s_pwm_count = 0;
    s_pin_count = 0;
    s_pwm_pending = 0;

    mock_hw.pwm_duty             = 0;
    mock_hw.pwm_freq_hz          = 0;
    mock_hw.pwm_ready            = false;
    mock_hw.sleep_timer_us       = 0;
    mock_hw.woke_from_timer      = how == MOCK_BOOT_WAKE;
    mock_hw.no_light_sleep_locks = 0;
    mock_hw.light_sleep_enabled  = false;
    mock_hw.could_light_sleep    = false;

    if (how != MOCK_BOOT_WAKE && s_rtc_image) {
        rtc_copy(rtc_start, s_rtc_image, (size_t)(rtc_end - rtc_start));
    }
}

void mock_hw_reset(void)
{
    memset(&mock_hw, 0, sizeof(mock_hw));
    mock_hw.adc_calibrated = true;
    mock_hw.usb_from_ms    = MOCK_NEVER;
    mock_hw.usb_until_ms   = MOCK_NEVER;
    mock_hw.usb_dropout_ms = MOCK_NEVER;
    mock_hw.boot_from_ms   = MOCK_NEVER;
    mock_hw.boot_until_ms  = MOCK_NEVER;
    s_random               = 12345;
}

void mock_usb_host(int64_t from_ms, int64_t until_ms)
{
    mock_hw.usb_from_ms  = from_ms;
    mock_hw.usb_until_ms = until_ms;
}

/* ---- GPIO ---------------------------------------------------------------- */

esp_err_t gpio_config(const gpio_config_t *config)
{
    for (int pin = 0; pin < MOCK_PINS; pin++) {
        if (config->pin_bit_mask & BIT64(pin)) {
            mock_hw.pin_output[pin] = config->mode == GPIO_MODE_OUTPUT;
            pad_follow_driver(pin);
        }
    }
    return ESP_OK;
}

esp_err_t gpio_set_level(gpio_num_t gpio, uint32_t level)
{
    mock_hw.pin_driver[gpio] = level ? 1 : 0;
    pad_follow_driver(gpio);
    return ESP_OK;
}

int gpio_get_level(gpio_num_t gpio)
{
    if (gpio == MOCK_PIN_BOOT) {
        const int64_t now = mock_now_ms();
        return now >= mock_hw.boot_from_ms && now < mock_hw.boot_until_ms ? 0 : 1;
    }
    return mock_hw.pin_level[gpio];
}

esp_err_t gpio_set_direction(gpio_num_t gpio, gpio_mode_t mode)
{
    mock_hw.pin_output[gpio] = mode == GPIO_MODE_OUTPUT;
    pad_follow_driver(gpio);
    return ESP_OK;
}

esp_err_t gpio_hold_en(gpio_num_t gpio)
{
    mock_hw.pin_hold[gpio] = true;
    return ESP_OK;
}

esp_err_t gpio_hold_dis(gpio_num_t gpio)
{
    mock_hw.pin_hold[gpio] = false;
    pad_follow_driver(gpio);
    return ESP_OK;
}

/* ---- LEDC ---------------------------------------------------------------- */

esp_err_t ledc_timer_config(const ledc_timer_config_t *config)
{
    /* The timer divides its clock by at least one for every count of the resolution. */
    if (((uint64_t)config->freq_hz << config->duty_resolution) > PWM_CLOCK_HZ) {
        mock_log(ESP_LOG_ERROR, "ledc", "requested frequency %u and duty resolution %d can not be achieved",
                 (unsigned)config->freq_hz, (int)config->duty_resolution);
        return ESP_FAIL;
    }
    mock_hw.pwm_freq_hz = config->freq_hz;
    return ESP_OK;
}

esp_err_t ledc_channel_config(const ledc_channel_config_t *config)
{
    mock_hw.pwm_ready = true;
    s_pwm_pending     = config->duty;
    pwm_apply(config->duty);
    return ESP_OK;
}

esp_err_t ledc_set_duty(ledc_mode_t mode, ledc_channel_t channel, uint32_t duty)
{
    s_pwm_pending = duty;
    return ESP_OK;
}

esp_err_t ledc_update_duty(ledc_mode_t mode, ledc_channel_t channel)
{
    pwm_apply(s_pwm_pending);
    return ESP_OK;
}

/* ---- ADC ----------------------------------------------------------------- */

static struct mock_adc {
    int unused;
} s_adc_unit;
static struct mock_adc_cali {
    int unused;
} s_adc_cali;

esp_err_t adc_oneshot_new_unit(const adc_oneshot_unit_init_cfg_t *init_config, adc_oneshot_unit_handle_t *ret_unit)
{
    *ret_unit = &s_adc_unit;
    return ESP_OK;
}

esp_err_t adc_oneshot_config_channel(adc_oneshot_unit_handle_t handle, adc_channel_t channel,
                                     const adc_oneshot_chan_cfg_t *config)
{
    return ESP_OK;
}

/* With calibration the raw value is the pin voltage in millivolts, and the conversion below
 * hands it back unchanged. Without it, a 12-bit count of the 3.3 V range. */
esp_err_t adc_oneshot_read(adc_oneshot_unit_handle_t handle, adc_channel_t channel, int *out_raw)
{
    uint32_t pack_mv = mock_hw.pack_mv;
    if (mock_hw.float_hi_mv) {
        s_random = s_random * 1103515245u + 12345u;
        pack_mv  = mock_hw.float_lo_mv + (s_random >> 8) % (mock_hw.float_hi_mv - mock_hw.float_lo_mv + 1);
    }
    uint32_t pin_mv = (uint32_t)((uint64_t)pack_mv * 10000 / DIVIDER_X10000);
    if (pin_mv > PIN_MAX_MV) {
        pin_mv = PIN_MAX_MV;
    }
    *out_raw = mock_hw.adc_calibrated ? (int)pin_mv : (int)(pin_mv * 4095 / PIN_MAX_MV);
    return ESP_OK;
}

esp_err_t adc_cali_create_scheme_curve_fitting(const adc_cali_curve_fitting_config_t *config,
                                               adc_cali_handle_t *ret_handle)
{
    if (!mock_hw.adc_calibrated) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    *ret_handle = &s_adc_cali;
    return ESP_OK;
}

esp_err_t adc_cali_raw_to_voltage(adc_cali_handle_t handle, int raw, int *voltage)
{
    *voltage = raw;
    return ESP_OK;
}

/* ---- USB ----------------------------------------------------------------- */

bool usb_serial_jtag_is_connected(void)
{
    const int64_t now = mock_now_ms();
    if (now >= mock_hw.usb_dropout_ms && now < mock_hw.usb_dropout_ms + USB_DROPOUT_MS) {
        return false;
    }
    return now >= mock_hw.usb_from_ms && now < mock_hw.usb_until_ms;
}

/* ---- Power management ---------------------------------------------------- */

struct mock_pm_lock {
    esp_pm_lock_type_t type;
    int                count;
};

static void pm_changed(void)
{
    if (mock_hw.light_sleep_enabled && mock_hw.no_light_sleep_locks == 0) {
        mock_hw.could_light_sleep = true;
    }
}

esp_err_t esp_pm_configure(const void *config)
{
    mock_hw.light_sleep_enabled = ((const esp_pm_config_t *)config)->light_sleep_enable;
    pm_changed();
    return ESP_OK;
}

esp_err_t esp_pm_lock_create(esp_pm_lock_type_t lock_type, int arg, const char *name, esp_pm_lock_handle_t *out_handle)
{
    struct mock_pm_lock *lock = calloc(1, sizeof(*lock));
    lock->type                = lock_type;
    *out_handle               = lock;
    return ESP_OK;
}

esp_err_t esp_pm_lock_acquire(esp_pm_lock_handle_t handle)
{
    handle->count++;
    if (handle->type == ESP_PM_NO_LIGHT_SLEEP) {
        mock_hw.no_light_sleep_locks++;
    }
    return ESP_OK;
}

esp_err_t esp_pm_lock_release(esp_pm_lock_handle_t handle)
{
    if (handle->count == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    handle->count--;
    if (handle->type == ESP_PM_NO_LIGHT_SLEEP) {
        mock_hw.no_light_sleep_locks--;
        pm_changed();
    }
    return ESP_OK;
}

/* ---- Sleep and NVS ------------------------------------------------------- */

esp_sleep_wakeup_cause_t esp_sleep_get_wakeup_cause(void)
{
    return mock_hw.woke_from_timer ? ESP_SLEEP_WAKEUP_TIMER : ESP_SLEEP_WAKEUP_UNDEFINED;
}

esp_err_t esp_sleep_enable_timer_wakeup(uint64_t time_in_us)
{
    mock_hw.sleep_timer_us = time_in_us;
    return ESP_OK;
}

esp_err_t nvs_flash_init(void)
{
    mock_hw.nvs_inits++;
    return ESP_OK;
}

esp_err_t nvs_flash_erase(void)
{
    mock_hw.nvs_erases++;
    return ESP_OK;
}
