#pragma once

/*
 * Lightweight MAVLink frame counter shared by the TCP and UDP backends.
 * Pure C with no ESP-IDF dependencies so it is host-testable.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t tail[300];
    int tail_len;
    uint64_t frames;
    uint64_t heartbeats;
} mavlink_stats_t;

/* Counts MAVLink 1/2 frames and heartbeats. Does not verify CRC or alter data. */
void mavlink_scan(mavlink_stats_t *st, const uint8_t *data, int len);

#ifdef __cplusplus
}
#endif
