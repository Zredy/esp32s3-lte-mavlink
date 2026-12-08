#pragma once

/*
 * Onboard WS2812 status LED.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    STATUS_LED_BOOT,
    STATUS_LED_MODEM_WAIT,
    STATUS_LED_NET_WAIT,
    STATUS_LED_TS_CONNECTING,
    STATUS_LED_TS_UP,
    STATUS_LED_GCS_CONNECTED,
    STATUS_LED_MAVLINK_ACTIVE,
    STATUS_LED_ERROR,
} status_led_state_t;

/* Optional and fail-open: returns an error only for logging; callers ignore it. */
esp_err_t status_led_init(void);

void status_led_set(status_led_state_t state);

#ifdef __cplusplus
}
#endif
