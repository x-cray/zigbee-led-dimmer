/*
 * Mock of the parts of ESP-IDF that deal with time: FreeRTOS tasks, delays and queues,
 * esp_timer, the log, restart and deep sleep. See mock.h for how it behaves.
 *
 * One "baton" says which thread runs. Every other thread waits for it. A task that has to
 * wait finds out who is next in schedule() and passes the baton on; when no task is ready,
 * the task that is in schedule() moves the clock to the next thing that is due, runs timer
 * callbacks, and looks again.
 */
#include "mock.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

typedef enum { TASK_READY, TASK_RUNNING, TASK_BLOCKED, TASK_DEAD } task_state_t;

struct mock_task {
    const char        *name;
    TaskFunction_t     fn;
    void              *arg;
    unsigned           priority;
    task_state_t       state;
    int64_t            wake_us;    /* while blocked: when the wait ends; MOCK_NEVER for no end */
    struct mock_queue *waiting_on; /* while blocked: the queue that ends the wait early */
    uint64_t           ready_seq;  /* first come, first served among equal priorities */
    struct mock_task  *next;
};

struct mock_queue {
    unsigned length;
    unsigned count;
    size_t   item_size;
    uint8_t *items;
};

struct mock_timer {
    esp_timer_cb_t     cb;
    void              *arg;
    bool               active;
    int64_t            due_us;
    uint64_t           period_us;
    uint64_t           seq;
    unsigned           boot;
    struct mock_timer *next;
};

static pthread_mutex_t s_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  s_cond  = PTHREAD_COND_INITIALIZER;

static struct mock_task           s_test  = {.name = "test", .state = TASK_RUNNING};
static struct mock_task          *s_baton = &s_test; /* the one that runs */
static __thread struct mock_task *t_self;            /* not set in the test's own thread */

static struct mock_task  *s_tasks; /* of this boot, without the test */
static struct mock_timer *s_timers;
static int64_t            s_now_us = (int64_t)MOCK_BOOT_MS * 1000;
static uint64_t           s_seq;
static unsigned           s_boot;
static mock_state_t       s_state;
static bool               s_in_callback;
static jmp_buf            s_callback_jmp;

jmp_buf mock_call_jmp;
bool    mock_call_armed;

/* ---- Log ----------------------------------------------------------------- */

typedef struct {
    int64_t us;
    char    level;
    char   *line;
} log_line_t;

static log_line_t *s_log;
static int         s_log_count, s_log_room;
bool               mock_log_echo;

static void log_print_line(const log_line_t *l)
{
    printf("    %c (%lld) %s\n", l->level, (long long)(l->us / 1000), l->line);
}

void mock_log(esp_log_level_t level, const char *tag, const char *format, ...)
{
    char    text[512];
    va_list ap;
    va_start(ap, format);
    const int n = snprintf(text, sizeof(text), "%s: ", tag);
    vsnprintf(text + n, sizeof(text) - (size_t)n, format, ap);
    va_end(ap);

    if (s_log_count == s_log_room) {
        s_log_room = s_log_room ? s_log_room * 2 : 256;
        s_log      = realloc(s_log, (size_t)s_log_room * sizeof(*s_log));
    }
    log_line_t *l = &s_log[s_log_count++];
    l->us         = s_now_us;
    l->level      = "NEWIDV"[level];
    l->line       = strdup(text);
    if (mock_log_echo) {
        log_print_line(l);
    }
}

int mock_log_count(const char *text)
{
    int n = 0;
    for (int i = 0; i < s_log_count; i++) {
        n += strstr(s_log[i].line, text) != NULL;
    }
    return n;
}

bool mock_log_has(const char *text)
{
    return mock_log_count(text) > 0;
}

int64_t mock_log_ms(const char *text)
{
    for (int i = 0; i < s_log_count; i++) {
        if (strstr(s_log[i].line, text)) {
            return s_log[i].us / 1000;
        }
    }
    return -1;
}

int64_t mock_log_last_ms(const char *text)
{
    for (int i = s_log_count - 1; i >= 0; i--) {
        if (strstr(s_log[i].line, text)) {
            return s_log[i].us / 1000;
        }
    }
    return -1;
}

void mock_log_clear(void)
{
    for (int i = 0; i < s_log_count; i++) {
        free(s_log[i].line);
    }
    s_log_count = 0;
}

void mock_log_print(void)
{
    for (int i = 0; i < s_log_count; i++) {
        log_print_line(&s_log[i]);
    }
}

void mock_fatal(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    printf("\nMOCK: ");
    vprintf(format, ap);
    printf("\n  at %lld ms after reset; the firmware's log up to here:\n", (long long)(s_now_us / 1000));
    va_end(ap);
    mock_log_print();
    fflush(stdout);
    _exit(70);
}

void mock_abort(const char *what, const char *file, int line)
{
    mock_fatal("%s failed at %s:%d. On the chip this is a crash and a restart.", what, file, line);
}

/* ---- The baton ----------------------------------------------------------- */

static struct mock_task *self(void)
{
    return t_self ? t_self : &s_test;
}

static void baton_give(struct mock_task *to)
{
    pthread_mutex_lock(&s_mutex);
    s_baton = to;
    pthread_cond_broadcast(&s_cond);
    pthread_mutex_unlock(&s_mutex);
}

static void baton_wait(struct mock_task *me)
{
    pthread_mutex_lock(&s_mutex);
    while (s_baton != me) {
        pthread_cond_wait(&s_cond, &s_mutex);
    }
    pthread_mutex_unlock(&s_mutex);
}

/* ---- Scheduler ----------------------------------------------------------- */

static void make_ready(struct mock_task *t)
{
    t->state     = TASK_READY;
    t->ready_seq = ++s_seq;
}

static bool runs_before(const struct mock_task *a, const struct mock_task *b)
{
    return !b || a->priority > b->priority || (a->priority == b->priority && a->ready_seq < b->ready_seq);
}

static struct mock_task *pick_ready(void)
{
    struct mock_task *best = s_test.state == TASK_READY ? &s_test : NULL;
    for (struct mock_task *t = s_tasks; t; t = t->next) {
        if (t->state == TASK_READY && runs_before(t, best)) {
            best = t;
        }
    }
    return best;
}

static int64_t next_due_us(void)
{
    int64_t due = s_test.state == TASK_BLOCKED ? s_test.wake_us : MOCK_NEVER;
    for (const struct mock_task *t = s_tasks; t; t = t->next) {
        if (t->state == TASK_BLOCKED && t->wake_us < due) {
            due = t->wake_us;
        }
    }
    for (const struct mock_timer *t = s_timers; t; t = t->next) {
        if (t->active && t->due_us < due) {
            due = t->due_us;
        }
    }
    return due;
}

static void wake_due_tasks(void)
{
    for (struct mock_task *t = s_tasks; t; t = t->next) {
        if (t->state == TASK_BLOCKED && t->wake_us <= s_now_us) {
            make_ready(t);
        }
    }
    if (s_test.state == TASK_BLOCKED && s_test.wake_us <= s_now_us) {
        make_ready(&s_test);
    }
}

/* Timer callbacks run here, in whichever thread is moving the clock. On the chip they run
 * in the esp_timer task, which outranks every task of the firmware. */
static void run_due_timers(void)
{
    while (s_state == MOCK_RUNNING) {
        struct mock_timer *due = NULL;
        for (struct mock_timer *t = s_timers; t; t = t->next) {
            if (t->active && t->due_us <= s_now_us &&
                (!due || t->due_us < due->due_us || (t->due_us == due->due_us && t->seq < due->seq))) {
                due = t;
            }
        }
        if (!due) {
            return;
        }
        if (due->period_us) {
            due->due_us += (int64_t)due->period_us;
        } else {
            due->active = false;
        }
        s_in_callback = true;
        if (setjmp(s_callback_jmp) == 0) {
            due->cb(due->arg);
        }
        s_in_callback = false;
    }
}

/* Called by a task that has just marked itself as blocked, ready (to let others go first)
 * or dead. Comes back when it is this task's turn again. */
static void schedule(struct mock_task *me)
{
    for (;;) {
        if (s_state != MOCK_RUNNING) {
            /* The chip has restarted or sleeps: only the test goes on. */
            if (me == &s_test) {
                me->state = TASK_RUNNING;
                if (mock_call_armed) {
                    longjmp(mock_call_jmp, 1);
                }
                return;
            }
            baton_give(&s_test);
            baton_wait(me); /* for ever: nothing hands the baton to a task of an ended boot */
        }

        struct mock_task *next = pick_ready();
        if (next == me) {
            me->state = TASK_RUNNING;
            return;
        }
        if (next) {
            baton_give(next);
            baton_wait(me);
            if (s_state == MOCK_RUNNING || me != &s_test) {
                me->state = TASK_RUNNING;
                return;
            }
            continue; /* the test, woken because the chip stopped */
        }

        const int64_t due_us = next_due_us();
        if (due_us == MOCK_NEVER) {
            mock_fatal("every task waits for ever (task \"%s\" was the last to wait)", me->name);
        }
        if (due_us > s_now_us) {
            s_now_us = due_us;
        }
        run_due_timers();
        wake_due_tasks();
    }
}

static void block(struct mock_task *me, TickType_t ticks, struct mock_queue *queue)
{
    if (s_in_callback) {
        mock_fatal("a timer callback waits (vTaskDelay or a queue read); on the chip that stalls every timer");
    }
    me->state      = TASK_BLOCKED;
    me->wake_us    = ticks == portMAX_DELAY ? MOCK_NEVER : s_now_us + (int64_t)ticks * 1000;
    me->waiting_on = queue;
    schedule(me);
    me->waiting_on = NULL;
}

void mock_halt(mock_state_t state)
{
    struct mock_task *me = self();
    s_state              = state;
    if (s_in_callback) {
        longjmp(s_callback_jmp, 1);
    }
    if (me == &s_test) {
        if (!mock_call_armed) {
            mock_fatal("the firmware %s in a call that the test did not wrap in MOCK_CALL()",
                       state == MOCK_RESTARTED ? "restarted" : "went to deep sleep");
        }
        longjmp(mock_call_jmp, 1);
    }
    me->state = TASK_DEAD;
    schedule(me);
    abort(); /* not reached */
}

/* ---- Clock for the test -------------------------------------------------- */

int64_t mock_now_ms(void)
{
    return s_now_us / 1000;
}

static void test_wait_until_us(int64_t at_us)
{
    if (self() != &s_test) {
        mock_fatal("mock_wait_ms() called from a task of the firmware");
    }
    if (s_state != MOCK_RUNNING) {
        return;
    }
    s_test.state      = TASK_BLOCKED;
    s_test.wake_us    = at_us > s_now_us ? at_us : s_now_us;
    s_test.waiting_on = NULL;
    const bool armed  = mock_call_armed;
    mock_call_armed   = false; /* a stop of the chip ends this wait; it is not a call into the firmware */
    schedule(&s_test);
    mock_call_armed = armed;
}

void mock_wait_ms(uint32_t ms)
{
    test_wait_until_us(s_now_us + (int64_t)ms * 1000);
}

void mock_wait_until_ms(int64_t at_ms)
{
    test_wait_until_us(at_ms * 1000);
}

mock_state_t mock_state(void)
{
    return s_state;
}

void mock_boot(mock_boot_t how)
{
    if (self() != &s_test) {
        mock_fatal("mock_boot() called from a task of the firmware");
    }
    /* Their threads stay where they wait, for good. */
    for (struct mock_task *t = s_tasks; t; t = t->next) {
        t->state = TASK_DEAD;
    }
    for (struct mock_timer *t = s_timers; t; t = t->next) {
        t->active = false;
    }
    s_tasks       = NULL;
    s_timers      = NULL;
    s_boot++;
    s_now_us      = (int64_t)MOCK_BOOT_MS * 1000;
    s_state       = MOCK_RUNNING;
    s_in_callback = false;
    s_test.state  = TASK_RUNNING;
    mock_hw_boot(how);
}

void mock_reset(void)
{
    mock_hw_reset();
    mock_boot(MOCK_BOOT_POWER_ON);
    mock_log_clear();
}

/* ---- Restart and sleep --------------------------------------------------- */

void esp_restart(void)
{
    mock_halt(MOCK_RESTARTED);
}

void esp_deep_sleep_start(void)
{
    mock_halt(MOCK_DEEP_SLEEP);
}

/* ---- FreeRTOS ------------------------------------------------------------ */

static void *task_thread(void *arg)
{
    struct mock_task *t = arg;
    t_self              = t;
    baton_wait(t);
    t->state = TASK_RUNNING;
    t->fn(t->arg);
    mock_fatal("task \"%s\" returned from its function; on the chip that is a crash", t->name);
}

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack_depth, void *arg, UBaseType_t priority,
                       TaskHandle_t *out_handle)
{
    struct mock_task *t = calloc(1, sizeof(*t));
    t->name             = name;
    t->fn               = fn;
    t->arg              = arg;
    t->priority         = priority;
    make_ready(t);
    t->next = s_tasks;
    s_tasks = t;

    pthread_t      thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&thread, &attr, task_thread, t) != 0) {
        mock_fatal("could not start a thread for task \"%s\"", name);
    }
    pthread_attr_destroy(&attr);
    if (out_handle) {
        *out_handle = t;
    }
    return pdPASS;
}

void vTaskDelay(TickType_t ticks)
{
    struct mock_task *me = self();
    if (ticks == 0) {
        if (s_in_callback) {
            return;
        }
        make_ready(me); /* let the others that are ready go first */
        schedule(me);
        return;
    }
    block(me, ticks, NULL);
}

void vTaskDelete(TaskHandle_t task)
{
    struct mock_task *t = task ? task : self();
    if (t == &s_test) {
        mock_fatal("vTaskDelete() of the test itself");
    }
    t->state = TASK_DEAD;
    if (t == self()) {
        schedule(t);
        abort(); /* not reached */
    }
}

bool mock_task_exists(const char *name)
{
    for (const struct mock_task *t = s_tasks; t; t = t->next) {
        if (t->state != TASK_DEAD && strcmp(t->name, name) == 0) {
            return true;
        }
    }
    return false;
}

QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size)
{
    struct mock_queue *q = calloc(1, sizeof(*q));
    q->length            = length;
    q->item_size         = item_size;
    q->items             = calloc(length, item_size);
    return q;
}

BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t ticks_to_wait)
{
    struct mock_task *me       = self();
    const int64_t     until_us = ticks_to_wait == portMAX_DELAY ? MOCK_NEVER : s_now_us + (int64_t)ticks_to_wait * 1000;
    while (q->count == 0) {
        if (s_now_us >= until_us || s_state != MOCK_RUNNING) {
            return pdFALSE;
        }
        block(me, until_us == MOCK_NEVER ? portMAX_DELAY : (TickType_t)((until_us - s_now_us) / 1000), q);
    }
    memcpy(item, q->items, q->item_size);
    q->count--;
    memmove(q->items, q->items + q->item_size, q->count * q->item_size);
    return pdTRUE;
}

BaseType_t xQueueOverwrite(QueueHandle_t q, const void *item)
{
    if (q->length != 1) {
        mock_fatal("xQueueOverwrite() on a queue that holds more than one item");
    }
    memcpy(q->items, item, q->item_size);
    q->count = 1;
    for (struct mock_task *t = s_tasks; t; t = t->next) {
        if (t->state == TASK_BLOCKED && t->waiting_on == q) {
            make_ready(t);
        }
    }
    return pdPASS;
}

/* ---- esp_timer ----------------------------------------------------------- */

esp_err_t esp_timer_create(const esp_timer_create_args_t *create_args, esp_timer_handle_t *out_handle)
{
    struct mock_timer *t = calloc(1, sizeof(*t));
    t->cb                = create_args->callback;
    t->arg               = create_args->arg;
    t->boot              = s_boot;
    t->next              = s_timers;
    s_timers             = t;
    *out_handle          = t;
    return ESP_OK;
}

static esp_err_t timer_start(struct mock_timer *t, uint64_t delay_us, uint64_t period_us)
{
    if (!t || t->boot != s_boot || t->active) {
        return ESP_ERR_INVALID_STATE; /* as on the chip for a timer that is already running */
    }
    t->active    = true;
    t->due_us    = s_now_us + (int64_t)delay_us;
    t->period_us = period_us;
    t->seq       = ++s_seq;
    return ESP_OK;
}

esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t timeout_us)
{
    return timer_start(timer, timeout_us, 0);
}

esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t period_us)
{
    return timer_start(timer, period_us, period_us);
}

esp_err_t esp_timer_stop(esp_timer_handle_t timer)
{
    if (!timer || timer->boot != s_boot || !timer->active) {
        return ESP_ERR_INVALID_STATE;
    }
    timer->active = false;
    return ESP_OK;
}

int64_t esp_timer_get_time(void)
{
    return s_now_us;
}
