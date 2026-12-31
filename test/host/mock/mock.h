/*
 * The mocked ESP-IDF, as the host tests see it: a clock that only moves when the code under
 * test waits, the inputs a test sets (pack voltage, USB host, BOOT button), and what the
 * firmware did with its outputs (pins, PWM duty, sleep, log lines).
 *
 * The firmware's tasks are real threads, but only one of them runs at a time, and a task
 * keeps running until it waits (vTaskDelay, a queue read). The test is one of them, with
 * the lowest priority: the firmware runs while the test waits in mock_wait_ms(), and stands
 * still while the test looks at the result. Timer callbacks run from that same loop. So a
 * test is repeatable to the microsecond, and an hour of firmware time takes milliseconds.
 *
 * Differences from the chip that a test has to know:
 *  - A task that becomes ready does not cut in on the one that is running. It runs as soon
 *    as that one waits.
 *  - TEST_ASSERT_...() only works in the test itself. A callback that the firmware calls
 *    from one of its tasks may record things, not assert them.
 */
#pragma once

#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Clock --------------------------------------------------------------- */

#define MOCK_BOOT_MS 300 /* app_main() starts about this long after a reset */
#define MOCK_NEVER   INT64_MAX

int64_t mock_now_ms(void);                 /* time since reset, as esp_timer_get_time() counts it */
void    mock_wait_ms(uint32_t ms);         /* let the firmware run for this long; 0: whatever is due now */
void    mock_wait_until_ms(int64_t at_ms); /* the same, up to a time since reset */

/* ---- Restart and deep sleep ---------------------------------------------- */

typedef enum {
    MOCK_RUNNING,
    MOCK_RESTARTED,  /* esp_restart() */
    MOCK_DEEP_SLEEP, /* esp_deep_sleep_start() */
} mock_state_t;

/* Once the firmware has restarted or gone to sleep, nothing of it runs any more and the
 * clock stops: mock_wait_ms() comes back at once. */
mock_state_t mock_state(void);

extern jmp_buf mock_call_jmp;
extern bool    mock_call_armed;

/* For a call into the firmware that may end in a restart or in deep sleep, and so never
 * come back: battery_boot_check(), app_main(). Afterwards mock_state() tells which. */
#define MOCK_CALL(call)                   \
    do {                                  \
        mock_call_armed = true;           \
        if (setjmp(mock_call_jmp) == 0) { \
            call;                         \
        }                                 \
        mock_call_armed = false;          \
    } while (0)

typedef enum {
    MOCK_BOOT_POWER_ON, /* pin holds and RTC memory are gone */
    MOCK_BOOT_RESET,    /* a restart: RTC memory is loaded afresh, pin holds stay */
    MOCK_BOOT_WAKE,     /* timer wake-up from deep sleep: RTC memory and pin holds stay */
} mock_boot_t;

/* Start the chip again inside one test: the clock goes back to MOCK_BOOT_MS, tasks and
 * timers of the boot before are gone, peripherals are back at their reset state. What the
 * test has set (pack voltage, USB host, BOOT button) stays, and so does the log.
 *
 * The firmware's own variables are not set back, apart from the RTC memory. So this only
 * suits code that sets up everything it uses when it starts, as battery.c does. */
void mock_boot(mock_boot_t how);

/* A chip just powered on, with nothing connected, and an empty log. Runs before every test. */
void mock_reset(void);

/* ---- Log ----------------------------------------------------------------- */

extern bool mock_log_echo; /* print every line as it is written */

bool    mock_log_has(const char *text);     /* some line ("tag: message") contains the text */
int     mock_log_count(const char *text);
int64_t mock_log_ms(const char *text);      /* when the first such line was written; -1 if none */
int64_t mock_log_last_ms(const char *text); /* when the last one was */
void    mock_log_clear(void);
void    mock_log_print(void);

/* ---- Hardware ------------------------------------------------------------ */

#define MOCK_PINS     32
#define MOCK_PIN_BOOT 9 /* the BOOT button: low while pressed */

typedef struct {
    /* Set by the test */
    uint32_t pack_mv;        /* at the top of the divider; 0 with nothing connected */
    uint32_t float_lo_mv;    /* with float_hi_mv set, the battery pin floats: every sample */
    uint32_t float_hi_mv;    /*   reads somewhere in this range, given as a pack voltage */
    bool     adc_calibrated; /* the chip has ADC calibration data in eFuse */
    int64_t  usb_from_ms;    /* a USB host is seen from here ... */
    int64_t  usb_until_ms;   /* ... to here */
    int64_t  usb_dropout_ms; /* the driver's flag reads "no host" for 10 ms from here */
    int64_t  boot_from_ms;   /* BOOT is held from here ... */
    int64_t  boot_until_ms;  /* ... to here */

    /* Left by the firmware */
    int      pin_level[MOCK_PINS];  /* what is on the pad; a held pad keeps its level */
    int      pin_driver[MOCK_PINS]; /* what the driver was last told */
    bool     pin_hold[MOCK_PINS];
    bool     pin_output[MOCK_PINS];
    uint32_t pwm_duty;
    uint32_t pwm_freq_hz;
    bool     pwm_ready;
    uint64_t sleep_timer_us;       /* wake-up timer set for deep sleep */
    bool     woke_from_timer;      /* this boot is a timer wake-up from deep sleep */
    int      no_light_sleep_locks; /* power management locks held right now */
    bool     light_sleep_enabled;  /* esp_pm_configure() has switched light sleep on */
    bool     could_light_sleep;    /* at some time since boot, nothing held light sleep off */
    int      nvs_inits;
    int      nvs_erases;
} mock_hw_t;

extern mock_hw_t mock_hw;

void mock_usb_host(int64_t from_ms, int64_t until_ms); /* MOCK_NEVER as "until": the host stays */

uint32_t mock_pwm_at_ms(int64_t at_ms);                 /* the duty in effect at that time */
uint32_t mock_pwm_peak(int64_t from_ms, int64_t to_ms); /* the highest duty in that time */
uint32_t mock_pwm_lowest(int64_t from_ms, int64_t to_ms); /* and the lowest */
int      mock_pwm_changes(void);                        /* how often the duty changed */
int64_t  mock_pin_ms(int pin, int level);               /* when the pad last went to that level; -1: never */

/* ---- Tasks --------------------------------------------------------------- */

bool mock_task_exists(const char *name);

/* ---- For the mocks themselves -------------------------------------------- */

void mock_fatal(const char *format, ...) __attribute__((__noreturn__, format(printf, 1, 2)));
void mock_halt(mock_state_t state) __attribute__((__noreturn__));
void mock_hw_boot(mock_boot_t how);
void mock_hw_reset(void);
