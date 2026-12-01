#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start the ZTE mode-switch watchdog.
 *
 * Registers a second USB host client that watches for 19d2:1225 (the CD-ROM
 * personality) and sends the usb_modeswitch "standard eject" sequence so the
 * stick re-enumerates as 19d2:1405 (CDC-ECM). Must be called after the USB host
 * driver has been installed (usbh_cdc_driver_install()).
 */
esp_err_t modem_modeswitch_start(void);

#ifdef __cplusplus
}
#endif
