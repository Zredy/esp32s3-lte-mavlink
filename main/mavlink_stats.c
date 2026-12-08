/*
 * Lightweight MAVLink frame counter. See mavlink_stats.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include "mavlink_stats.h"

/*
 * It walks the frame length fields to distinguish a real MAVLink stream from
 * console text or a baud-mismatch garbage stream.
 */
void mavlink_scan(mavlink_stats_t *st, const uint8_t *data, int len)
{
    /* Single bridge task at a time, so a static scratch buffer is safe and
     * keeps 2 KB off the task stack. */
    static uint8_t tmp[2048];
    if (len > (int)sizeof(tmp) - st->tail_len) {
        /* Should not happen with 1 KB reads; drop the stale tail. */
        st->tail_len = 0;
    }
    memcpy(tmp, st->tail, st->tail_len);
    memcpy(tmp + st->tail_len, data, len);
    int n = st->tail_len + len;

    int i = 0;
    while (i < n) {
        if (tmp[i] == 0xFD) {                 /* MAVLink 2 */
            if (i + 10 > n) break;
            int payload = tmp[i + 1];
            int total = payload + 12;
            if (i + total > n) break;
            uint32_t msgid = tmp[i + 7] | (tmp[i + 8] << 8) | ((uint32_t)tmp[i + 9] << 16);
            st->frames++;
            if (msgid == 0) {
                st->heartbeats++;
            }
            i += total;
        } else if (tmp[i] == 0xFE) {          /* MAVLink 1 */
            if (i + 6 > n) break;
            int payload = tmp[i + 1];
            int total = payload + 8;
            if (i + total > n) break;
            uint8_t msgid = tmp[i + 5];
            st->frames++;
            if (msgid == 0) {
                st->heartbeats++;
            }
            i += total;
        } else {
            i++;
        }
    }

    int rem = n - i;
    if (rem > (int)sizeof(st->tail)) {
        rem = sizeof(st->tail);
    }
    memcpy(st->tail, tmp + i, rem);
    st->tail_len = rem;
}
