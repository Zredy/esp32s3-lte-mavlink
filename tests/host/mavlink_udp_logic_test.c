/*
 * Host tests for the UDP flush and peer rules (main/mavlink_udp_logic.c).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <stdlib.h>

#include "mavlink_udp_logic.h"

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

static void test_flush_rules(void)
{
    CHECK(udp_should_flush(1024, 0), "flush at exactly 1024 bytes");
    CHECK(!udp_should_flush(1023, 4), "no flush at 1023 bytes and 4 ms idle");
    CHECK(udp_should_flush(1, 5), "flush after 5 ms idle");
    CHECK(udp_should_flush(2000, 0), "flush above 1024 bytes (caller splits)");
}

static void test_peer_expiry(void)
{
    CHECK(!udp_peer_expired(1000, 16000), "peer alive at exactly 15 s");
    CHECK(udp_peer_expired(1000, 16001), "peer expired after 15 s");
}

static void test_peer_accept(void)
{
    udp_peer_t p = {0};
    CHECK(udp_peer_accept(&p, 0x0A000001u, 14550), "first sender becomes peer");
    CHECK(!udp_peer_accept(&p, 0x0A000001u, 14550), "same sender leaves peer unchanged");
    CHECK(udp_peer_accept(&p, 0x0A000002u, 14550), "new address replaces peer");
    CHECK(p.addr == 0x0A000002u && p.port == 14550, "replaced peer holds new address");
    CHECK(udp_peer_accept(&p, 0x0A000002u, 14551), "new port replaces peer");
}

int main(void)
{
    test_flush_rules();
    test_peer_expiry();
    test_peer_accept();

    if (s_failures) {
        printf("%d FAILED\n", s_failures);
        return EXIT_FAILURE;
    }
    printf("all passed\n");
    return EXIT_SUCCESS;
}
