/*
 * Pure state model for the onboard status LED. See status_led_logic.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "status_led_logic.h"

void status_led_model_init(status_led_model_t *m)
{
    m->link = STATUS_LED_BOOT;
    m->gcs = false;
    m->mavlink = false;
}

void status_led_model_set_link(status_led_model_t *m, status_led_state_t link)
{
    m->link = link;
}

void status_led_model_set_gcs(status_led_model_t *m, bool gcs, bool mavlink)
{
    m->gcs = gcs;
    m->mavlink = gcs && mavlink;
}

status_led_state_t status_led_model_resolve(const status_led_model_t *m)
{
    if (m->link != STATUS_LED_TS_UP) {
        return m->link;
    }
    if (m->mavlink) {
        return STATUS_LED_MAVLINK_ACTIVE;
    }
    if (m->gcs) {
        return STATUS_LED_GCS_CONNECTED;
    }
    return STATUS_LED_TS_UP;
}

bool status_led_heartbeat_stale(uint32_t last_heartbeat_ms, uint32_t now_ms)
{
    return (now_ms - last_heartbeat_ms) > STATUS_LED_HEARTBEAT_TIMEOUT_MS;
}
