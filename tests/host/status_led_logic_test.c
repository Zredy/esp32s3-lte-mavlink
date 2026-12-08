/*
 * Host test for the status LED state model (main/status_led_logic.c).
 * Build and run with tests/host/run.ps1. No ESP-IDF headers are used.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <stdlib.h>

#include "status_led_logic.h"

static int s_failures;

#define CHECK_STATE(expected, actual, what)                                   \
    do {                                                                       \
        status_led_state_t e_ = (expected);                                    \
        status_led_state_t a_ = (actual);                                      \
        if (e_ != a_) {                                                        \
            printf("FAIL %s: expected %d got %d\n", (what), (int)e_, (int)a_); \
            s_failures++;                                                      \
        } else {                                                               \
            printf("ok   %s\n", (what));                                       \
        }                                                                      \
    } while (0)

#define CHECK_BOOL(expected, actual, what)                                    \
    do {                                                                       \
        int e_ = (expected) ? 1 : 0;                                           \
        int a_ = (actual) ? 1 : 0;                                             \
        if (e_ != a_) {                                                        \
            printf("FAIL %s: expected %d got %d\n", (what), e_, a_);           \
            s_failures++;                                                      \
        } else {                                                               \
            printf("ok   %s\n", (what));                                       \
        }                                                                      \
    } while (0)

static void test_link_states_without_gcs(void)
{
    status_led_model_t m;
    status_led_model_init(&m);
    status_led_model_set_link(&m, STATUS_LED_BOOT);
    CHECK_STATE(STATUS_LED_BOOT, status_led_model_resolve(&m), "boot shows boot");

    status_led_model_set_link(&m, STATUS_LED_TS_UP);
    CHECK_STATE(STATUS_LED_TS_UP, status_led_model_resolve(&m), "tailscale up without GCS is green");
}

static void test_gcs_overlay_on_tailscale_up(void)
{
    status_led_model_t m;
    status_led_model_init(&m);
    status_led_model_set_link(&m, STATUS_LED_TS_UP);
    status_led_model_set_gcs(&m, 1, 0);
    CHECK_STATE(STATUS_LED_GCS_CONNECTED, status_led_model_resolve(&m), "GCS attached shows blue blink");

    status_led_model_set_gcs(&m, 1, 1);
    CHECK_STATE(STATUS_LED_MAVLINK_ACTIVE, status_led_model_resolve(&m), "heartbeat shows blue solid");

    status_led_model_set_gcs(&m, 0, 0);
    CHECK_STATE(STATUS_LED_TS_UP, status_led_model_resolve(&m), "GCS gone returns to green");
}

static void test_link_down_wins_over_gcs(void)
{
    status_led_model_t m;
    status_led_model_init(&m);
    status_led_model_set_link(&m, STATUS_LED_TS_UP);
    status_led_model_set_gcs(&m, 1, 1);
    status_led_model_set_link(&m, STATUS_LED_MODEM_WAIT);
    CHECK_STATE(STATUS_LED_MODEM_WAIT, status_led_model_resolve(&m), "modem unplug shows yellow during GCS session");
}

static void test_modem_flap_keeps_gcs_after_reattach(void)
{
    status_led_model_t m;
    status_led_model_init(&m);
    status_led_model_set_link(&m, STATUS_LED_TS_UP);
    status_led_model_set_gcs(&m, 1, 1);

    status_led_model_set_link(&m, STATUS_LED_MODEM_WAIT);
    status_led_model_set_link(&m, STATUS_LED_NET_WAIT);
    status_led_model_set_link(&m, STATUS_LED_TS_UP);
    CHECK_STATE(STATUS_LED_MAVLINK_ACTIVE, status_led_model_resolve(&m),
                "re-attach with Tailscale up restores MAVLink state");
}

static void test_dhcp_renewal_keeps_gcs(void)
{
    status_led_model_t m;
    status_led_model_init(&m);
    status_led_model_set_link(&m, STATUS_LED_TS_UP);
    status_led_model_set_gcs(&m, 1, 1);
    for (int i = 0; i < 5; i++) {
        status_led_model_set_link(&m, STATUS_LED_TS_UP);
    }
    CHECK_STATE(STATUS_LED_MAVLINK_ACTIVE, status_led_model_resolve(&m),
                "repeated TS_UP (DHCP renewal) keeps MAVLink state");
}

static void test_error_shows_red(void)
{
    status_led_model_t m;
    status_led_model_init(&m);
    status_led_model_set_link(&m, STATUS_LED_TS_UP);
    status_led_model_set_gcs(&m, 1, 1);
    status_led_model_set_link(&m, STATUS_LED_ERROR);
    CHECK_STATE(STATUS_LED_ERROR, status_led_model_resolve(&m), "error shows red over GCS state");
}

static void test_heartbeat_stale_after_timeout(void)
{
    CHECK_BOOL(0, status_led_heartbeat_stale(1000, 1000), "heartbeat fresh at receipt");
    CHECK_BOOL(0, status_led_heartbeat_stale(1000, 3999), "heartbeat fresh just before 3 s");
    CHECK_BOOL(1, status_led_heartbeat_stale(1000, 4001), "heartbeat stale after 3 s");
}

int main(void)
{
    test_link_states_without_gcs();
    test_gcs_overlay_on_tailscale_up();
    test_link_down_wins_over_gcs();
    test_modem_flap_keeps_gcs_after_reattach();
    test_dhcp_renewal_keeps_gcs();
    test_error_shows_red();
    test_heartbeat_stale_after_timeout();

    if (s_failures) {
        printf("%d FAILED\n", s_failures);
        return EXIT_FAILURE;
    }
    printf("all passed\n");
    return EXIT_SUCCESS;
}
