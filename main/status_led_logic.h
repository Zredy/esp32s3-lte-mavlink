#pragma once

/*
 * Pure state model for the onboard status LED. No ESP-IDF dependencies so it
 * can be tested on the host (tests/host/run.ps1).
 *
 * The link phase (boot, modem, network, Tailscale) and the GCS/MAVLink
 * overlay are kept separately. A link-down phase always shows. GCS and
 * MAVLink only show while the link is up, and they survive link flaps and
 * DHCP renewals instead of being overwritten by them.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stdint.h>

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

#define STATUS_LED_HEARTBEAT_TIMEOUT_MS 3000

typedef struct {
    status_led_state_t link;
    bool gcs;
    bool mavlink;
} status_led_model_t;

void status_led_model_init(status_led_model_t *m);
void status_led_model_set_link(status_led_model_t *m, status_led_state_t link);
void status_led_model_set_gcs(status_led_model_t *m, bool gcs, bool mavlink);
status_led_state_t status_led_model_resolve(const status_led_model_t *m);
bool status_led_heartbeat_stale(uint32_t last_heartbeat_ms, uint32_t now_ms);

#ifdef __cplusplus
}
#endif
