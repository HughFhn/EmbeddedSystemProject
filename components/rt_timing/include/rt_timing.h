#pragma once

/* Timing instrumentation for spec requirement 7 (see docs/timing.md).
 * With CONFIG_RT_TIMING off every hook is an empty inline function. */

#include <stdbool.h>
#include <stdint.h>
#include "sdkconfig.h"

#if CONFIG_RT_TIMING

void rt_timing_init(void);                       /* Timing pins low; before tasks start. */
void rt_timing_servo_release(uint32_t period_us); /* After xTaskDelayUntil returns. */
void rt_timing_servo_decision(bool hold);         /* With must_hold()'s result. */
void rt_timing_servo_done(void);                  /* End of the release's work. */
void rt_timing_estop_isr(void);                   /* First statement of the E-stop ISR. */
void rt_timing_proximity_wake(void);              /* After xQueueReceive returns. */
void rt_timing_tag_expired(int64_t age_us);       /* When a tag expires. */
void rt_timing_proximity_done(bool any_near);     /* Before publishing near_status. */
void rt_timing_report(void);                      /* Console: print statistics. */
void rt_timing_load_start(unsigned priority);     /* Load tasks, if CONFIG_RT_TIMING_LOAD. */

#else

static inline void rt_timing_init(void) {}
static inline void rt_timing_servo_release(uint32_t period_us) { (void)period_us; }
static inline void rt_timing_servo_decision(bool hold) { (void)hold; }
static inline void rt_timing_servo_done(void) {}
static inline void rt_timing_estop_isr(void) {}
static inline void rt_timing_proximity_wake(void) {}
static inline void rt_timing_tag_expired(int64_t age_us) { (void)age_us; }
static inline void rt_timing_proximity_done(bool any_near) { (void)any_near; }
static inline void rt_timing_report(void) {}
static inline void rt_timing_load_start(unsigned priority) { (void)priority; }

#endif
