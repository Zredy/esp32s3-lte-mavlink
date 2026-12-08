#pragma once

/*
 * UDP MAVLink backend (selected with APP_MAVLINK_TRANSPORT = APP_TRANSPORT_UDP).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Starts the UDP bridge task on APP_MAVLINK_UDP_PORT, bound to the VPN IP. */
esp_err_t mavlink_udp_start(void);

#ifdef __cplusplus
}
#endif
