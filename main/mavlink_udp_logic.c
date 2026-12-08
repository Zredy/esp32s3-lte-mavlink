/*
 * Pure flush and peer rules for the UDP MAVLink backend. See mavlink_udp_logic.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mavlink_udp_logic.h"

bool udp_should_flush(size_t len, uint32_t idle_ms)
{
    return len >= UDP_FLUSH_BYTES || (len > 0 && idle_ms >= UDP_FLUSH_IDLE_MS);
}

bool udp_peer_expired(uint32_t last_rx_ms, uint32_t now_ms)
{
    return (now_ms - last_rx_ms) > UDP_PEER_TIMEOUT_MS;
}

bool udp_peer_accept(udp_peer_t *peer, uint32_t addr, uint16_t port)
{
    if (peer->valid && peer->addr == addr && peer->port == port) {
        return false;
    }
    peer->addr = addr;
    peer->port = port;
    peer->valid = true;
    return true;
}
