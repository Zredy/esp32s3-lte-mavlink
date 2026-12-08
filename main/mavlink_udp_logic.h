#pragma once

/*
 * Pure flush and peer rules for the UDP MAVLink backend. No ESP-IDF
 * dependencies, so they are host-testable (tests/host/run.ps1).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UDP_FLUSH_BYTES      1024  /* keeps datagrams under the ~1280-byte Tailscale MTU */
#define UDP_FLUSH_IDLE_MS    5
#define UDP_PEER_TIMEOUT_MS  15000

typedef struct {
    uint32_t addr;   /* network byte order, as from sockaddr_in */
    uint16_t port;   /* network byte order */
    bool valid;
} udp_peer_t;

/* True when the buffered bytes should be sent now. */
bool udp_should_flush(size_t len, uint32_t idle_ms);

/* True when the peer has been silent for longer than UDP_PEER_TIMEOUT_MS. */
bool udp_peer_expired(uint32_t last_rx_ms, uint32_t now_ms);

/* Adopts (addr, port) as the peer. Returns true when the peer changed. */
bool udp_peer_accept(udp_peer_t *peer, uint32_t addr, uint16_t port);

#ifdef __cplusplus
}
#endif
