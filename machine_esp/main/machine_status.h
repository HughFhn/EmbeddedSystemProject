#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Why the machine is stopped right now, most serious first. CAUSE_NONE means running. */
typedef enum {
    CAUSE_NONE = 0,
    CAUSE_ESTOP,     /* E-stop pressed, until the reset button */
    CAUSE_REMOTE,    /* STOP command over MQTT, until RESUME */
    CAUSE_STALE,     /* no fresh presence status: fail safe */
    CAUSE_NEAR,      /* a tag is NEAR, or was within the 5 s grace period */
    CAUSE_COUNT
} stop_cause_t;

/* Two timers:
 *  - system timer:   esp_timer_get_time(), counts from boot, never pauses.
 *  - movement timer: runs only while the servo may move, pauses on any stop.
 * idle = system - movement. The servo task owns this and overwrites it in a
 * one-item mailbox every 50 ms. */
typedef struct {
    stop_cause_t cause;          /* current cause, CAUSE_NONE = running */
    int64_t moved_us;            /* movement timer: completed running intervals */
    int64_t since_us;            /* when the current run began */
    uint32_t stops;              /* running -> stopped transitions */
    int64_t last_stop_us;        /* 0 = never stopped */
} machine_status_t;

/* Movement timer at time now, including a running interval still open. */
static inline int64_t machine_moved_us(const machine_status_t *s, int64_t now)
{
    return s->moved_us + (s->cause == CAUSE_NONE ? now - s->since_us : 0);
}

/* One stop or resume, servo task -> MQTT task (buffered while offline).
 * STOP: cause = why it stopped. RESUME: cause = the stop that just ended. */
typedef struct {
    bool resume;
    stop_cause_t cause;
    int64_t at_us;
} machine_event_t;

/* Host commands, MQTT task -> servo task. RESUME clears only a remote STOP. */
typedef enum { CMD_STOP, CMD_RESUME } machine_cmd_t;

static inline const char *stop_cause_name(stop_cause_t cause)
{
    static const char *const names[CAUSE_COUNT] = {"NONE", "ESTOP", "REMOTE", "STALE", "NEAR"};
    return cause < CAUSE_COUNT ? names[cause] : "?";
}
