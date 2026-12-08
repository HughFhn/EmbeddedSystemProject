#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

/* Start the console task: prints each report_t snapshot from the reports
 * mailbox, plus the E-stop state, and every 10 s the minimum free stack (in
 * bytes) of the safety, servo, proximity and console tasks (plus rt_timing
 * statistics in the timing build). Lowest priority; never delays control. */
void console_start(QueueHandle_t reports, UBaseType_t priority);
