/*
 * Mock of the Zigbee library (esp-zigbee-lib): what the firmware asked of it, and the
 * coordinator's side for a test to play.
 *
 * The firmware only meets the library through the functions it calls and the handlers it
 * registers, so the mock stands in for all of it: the stack, the radio and the network.
 * How it answers is a model of the real library, and a test can be no better than that
 * model. Three parts of it were read from the library's compiled code and checked against
 * logs of the board: the way a level command is carried out (see the head of main.c), the
 * link quality a device needs to be joined through, and what a sleepy device hears of a
 * parent that stops answering. The rest is a plain stand-in: how long a search or a rejoin
 * takes, the text of the library's own log lines, the names of its signals.
 *
 * One boot per test: mock_boot() does not start this model again.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Stand-in timings, in ms. A rejoin that works was seen to take 0.4 s on the board; one
 * that fails is six tries of a scan each, 9.5 s in all. A search for an open network scans
 * all sixteen channels, and so does the scan that lists the devices in range. */
#define MOCK_ZB_FIRST_START_MS 10   /* starting the stack with no network stored */
#define MOCK_ZB_REJOIN_OK_MS   400
#define MOCK_ZB_REJOIN_FAIL_MS 9500
#define MOCK_ZB_SEARCH_MS      2300
#define MOCK_ZB_JOIN_MS        1500 /* from the end of the search to being on the network */
#define MOCK_ZB_SCAN_MS        2300

typedef struct {
    /* The network around the device. Set by the test, at any time. */
    bool    stored_network;       /* the device was on a network before and still has its data */
    bool    in_range;             /* a device of the network hears this one and answers it */
    bool    permit_join;          /* the network lets new devices in */
    uint8_t beacon_lqi;           /* link quality of that device's beacon */
    int8_t  rssi;                 /* of the parent's frames, once one has come in */
    uint8_t lqi;
    bool    parent_answers;       /* the parent acknowledges polls */
    uint32_t poll_early_us;       /* each poll comes this much before a whole interval is up */
    bool    refuse_commissioning; /* a request to start commissioning comes back with an error */
    int     stored_level;         /* the brightness the stack kept from before a reboot; -1: none */

    /* What the firmware asked for, and what came of it */
    bool     started;
    bool     device_registered;
    bool     joined;
    uint8_t  min_join_lqi;
    uint32_t keepalive_ms;
    bool     rx_on_when_idle;
    uint32_t channels;
    uint32_t ed_timeout_ms;
    int      scans;
    int      scans_cut_short; /* commissioning was started while a scan for the log was running */
    int      polls_failed;
    int64_t  last_failed_poll_ms;
    char     manufacturer[33];
    char     model[33];
} mock_zb_t;

extern mock_zb_t mock_zb;

void mock_zb_reset(void); /* runs before every test: factory new, a network in range with joining open */

/* Every request of the firmware to get onto a network, in the order they were made. */
int     mock_zb_tries(void);
int64_t mock_zb_try_ms(int index);       /* when; a negative index counts from the last one */
bool    mock_zb_try_is_search(int index); /* a search for an open network, not a rejoin */

/* Commands from the coordinator. The device has to be on the network. */
void mock_zb_on(void);
void mock_zb_off(void);
void mock_zb_move_to_level(uint8_t level, uint16_t transition_ds, bool with_on_off); /* tenths of a second */
void mock_zb_step(bool up, uint8_t size, uint16_t transition_ds);
void mock_zb_stop(void);

/* The network acting on the device. Wrap these in MOCK_CALL() where the firmware may restart. */
void mock_zb_leave(bool rejoin);
void mock_zb_signal(uint16_t type, const void *params);
void mock_zb_beacon(uint16_t panid, uint8_t channel, uint16_t short_addr, int8_t rssi, uint8_t lqi, bool permit_join);

/* What the device holds, and what it has sent to the coordinator. */
bool    mock_zb_light_on(void);                               /* the OnOff attribute */
uint8_t mock_zb_level(void);                                  /* the CurrentLevel attribute */
int     mock_zb_attr(uint16_t cluster, uint16_t attr);        /* a one-byte attribute; -1: there is none */
int     mock_zb_reports(uint16_t cluster, uint16_t attr);     /* how many reports of it went out */
int     mock_zb_last_report(uint16_t cluster, uint16_t attr); /* the value in the last one; -1: none */
extern int mock_zb_reports_off_network;                          /* reports asked for while not joined */
