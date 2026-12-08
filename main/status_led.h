#pragma once

/*
 * Onboard WS2812 status LED.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>

#include "esp_err.h"
#include "status_led_logic.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Optional and fail-open: returns an error only for logging; callers ignore it. */
esp_err_t status_led_init(void);

/* Link phase: boot, modem, network, Tailscale. */
void status_led_set(status_led_state_t state);

/* GCS overlay: shown only while the link is up. */
void status_led_set_gcs(bool gcs, bool mavlink);

#ifdef __cplusplus
}
#endif
