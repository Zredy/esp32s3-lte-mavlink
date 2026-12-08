/*
 * Host tests for the MAVLink frame counter (main/mavlink_stats.c).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mavlink_stats.h"

static int s_failures;

#define CHECK(cond, what)                       \
    do {                                        \
        if (!(cond)) {                          \
            printf("FAIL %s\n", (what));        \
            s_failures++;                       \
        } else {                                \
            printf("ok   %s\n", (what));        \
        }                                       \
    } while (0)

/* MAVLink 2 heartbeat: 0xFD, len 9, flags 0,0, seq, sysid, compid, msgid 0. */
static const uint8_t k_v2_heartbeat[21] = {
    0xFD, 9, 0, 0, 0, 1, 1, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0,
    0x00, 0x00,
};

/* MAVLink 1 heartbeat: 0xFE, len 9, seq, sysid, compid, msgid 0. */
static const uint8_t k_v1_heartbeat[17] = {
    0xFE, 9, 0, 1, 1, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0,
    0x00, 0x00,
};

/* MAVLink 2 frame with msgid 30 (not a heartbeat). */
static uint8_t k_v2_attitude[21];

static void test_heartbeats_counted(void)
{
    mavlink_stats_t st = {0};
    mavlink_scan(&st, k_v2_heartbeat, sizeof(k_v2_heartbeat));
    CHECK(st.frames == 1 && st.heartbeats == 1, "v2 heartbeat counted");

    mavlink_stats_t st1 = {0};
    mavlink_scan(&st1, k_v1_heartbeat, sizeof(k_v1_heartbeat));
    CHECK(st1.frames == 1 && st1.heartbeats == 1, "v1 heartbeat counted");
}

static void test_non_heartbeat_not_counted(void)
{
    memcpy(k_v2_attitude, k_v2_heartbeat, sizeof(k_v2_attitude));
    k_v2_attitude[7] = 30;
    mavlink_stats_t st = {0};
    mavlink_scan(&st, k_v2_attitude, sizeof(k_v2_attitude));
    CHECK(st.frames == 1 && st.heartbeats == 0, "non-heartbeat frame counted but not as heartbeat");
}

static void test_frame_split_across_reads(void)
{
    mavlink_stats_t st = {0};
    mavlink_scan(&st, k_v2_heartbeat, 10);
    CHECK(st.frames == 0, "partial frame not yet counted");
    mavlink_scan(&st, k_v2_heartbeat + 10, sizeof(k_v2_heartbeat) - 10);
    CHECK(st.frames == 1 && st.heartbeats == 1, "frame split across reads counted once");
}

static void test_garbage_ignored(void)
{
    const uint8_t text[] = "hello console\r\n";
    mavlink_stats_t st = {0};
    mavlink_scan(&st, text, sizeof(text) - 1);
    CHECK(st.frames == 0 && st.heartbeats == 0, "plain text is not counted as frames");
}

int main(void)
{
    test_heartbeats_counted();
    test_non_heartbeat_not_counted();
    test_frame_split_across_reads();
    test_garbage_ignored();

    if (s_failures) {
        printf("%d FAILED\n", s_failures);
        return EXIT_FAILURE;
    }
    printf("all passed\n");
    return EXIT_SUCCESS;
}
