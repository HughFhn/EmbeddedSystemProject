#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Why the machine is stopped right now. CAUSE_NONE means running. */
typedef enum {
    CAUSE_NONE = 0,
    CAUSE_ESTOP,    /* E-stop ISR latched (until reboot) */
    CAUSE_NEAR,     /* a tag is NEAR, or was within the grace period */
    CAUSE_STALE,    /* no fresh presence status: fail safe */
    CAUSE_REMOTE,   /* STOP command from the host/dashboard */
    CAUSE_COUNT
} stop_cause_t;

/* Two timers:
 *  - system timer:   esp_timer_get_time(), counts from boot, never pauses.
 *  - movement timer: a stopwatch in the servo task, runs only while the arm
 *                    may move, pauses on any stop.
 * downtime = system timer - movement timer. The servo task owns this and
 * overwrites it in a one-item mailbox every 50 ms. */
typedef struct {
    stop_cause_t cause;          /* current cause, CAUSE_NONE = running */
    int64_t moved_us;            /* movement timer: completed running intervals */
    int64_t since_us;            /* when the current state began */
    uint32_t stops;              /* running -> stopped transitions */
    int64_t last_stop_us;        /* 0 = never stopped */
} machine_status_t;

/* Movement timer at time now, including a running interval still open. */
static inline int64_t machine_moved_us(const machine_status_t *s, int64_t now)
{
    return s->moved_us + (s->cause == CAUSE_NONE ? now - s->since_us : 0);
}

/* One stop or resume, queued to the MQTT task (buffered while offline). */
typedef struct {
    uint32_t seq;
    stop_cause_t cause;          /* CAUSE_NONE = resumed */
    int64_t at_us;
} machine_event_t;

/* Host commands. RESUME only clears a remote STOP, never an E-stop. */
typedef enum { CMD_STOP, CMD_RESUME } machine_cmd_t;

typedef struct {
    machine_cmd_t cmd;
    bool applied;                /* false: rejected (nothing to resume) */
} cmd_reply_t;

static inline const char *stop_cause_name(stop_cause_t cause)
{
    static const char *const names[CAUSE_COUNT] = {"none", "estop", "near", "stale", "remote"};
    return cause < CAUSE_COUNT ? names[cause] : "?";
}
