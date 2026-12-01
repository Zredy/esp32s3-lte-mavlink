#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Start MicroLink. Call only after the ECM interface has a DHCP lease. */
esp_err_t tailscale_link_start(void);

bool tailscale_link_is_up(void);

/* Tailscale VPN IPv4 address in host byte order, 0 if not assigned. */
uint32_t tailscale_link_ip(void);

#ifdef __cplusplus
}
#endif
