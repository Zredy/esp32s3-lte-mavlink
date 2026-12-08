#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Stage 2B: TCP listener on port 5760 bound to the Tailscale VPN IP.
 * Currently echoes bytes so connectivity can be tested with nc/ncat.
 * Stage 2C replaces the echo with the Pixhawk UART bridge.
 */
esp_err_t mavlink_bridge_start(void);

/* Configures and installs UART1 for the autopilot. Shared by TCP and UDP. */
esp_err_t mavlink_uart_init(void);

#ifdef __cplusplus
}
#endif
