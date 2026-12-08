#pragma once

/*
 * ============================================================================
 *  USER CONFIGURATION
 * ============================================================================
 *  This is the one file most users need to edit for their hardware.
 *  Nothing in this repository contains credentials, private IPs or keys.
 *
 *  UART wiring (Pixhawk TELEM port, 3-wire by default):
 *      ESP32-S3 GPIO17 (TX)  -> Pixhawk TELEM RX (pin 3)
 *      ESP32-S3 GPIO18 (RX)  <- Pixhawk TELEM TX (pin 2)
 *      GND                   <-> Pixhawk TELEM GND (pin 6)
 *      Do NOT connect the TELEM 5V pin.
 *
 *  PX4:  SER_TELx_BAUD = 57600, MAV_x_CONFIG = the TELEM port,
 *        MAV_x_MODE = Normal, MAV_x_FLOW_CTRL = 0 (for 3-wire).
 *  ArduPilot: SERIALx_BAUD = 57, SERIALx_PROTOCOL = 2 (MAVLink2).
 * ============================================================================
 */

#include "driver/uart.h"

/* ---- USB LTE modem: ZTE MF831 (change only if using a compatible ZTE stick) */
#define APP_MODEM_VID        0x19D2
#define APP_MODEM_PID        0x1405  /* CDC-ECM personality after mode switch   */
#define APP_MODEM_CDROM_PID  0x1225  /* ZeroCD CD-ROM personality before eject  */

/* ---- MAVLink UART to the flight controller -------------------------------- */
#define APP_MAVLINK_UART     UART_NUM_1
#define APP_MAVLINK_TX_GPIO  17
#define APP_MAVLINK_RX_GPIO  18
#define APP_MAVLINK_BAUD     57600

/*
 * Hardware flow control is optional. Leave 0 for 3-wire (TX/RX/GND).
 * If you set 1, wire:
 *      ESP GPIO16 (RTS) -> Pixhawk CTS (pin 4)
 *      ESP GPIO15 (CTS) <- Pixhawk RTS (pin 5)
 * and enable flow control on the autopilot port as well.
 */
#define APP_MAVLINK_FLOW_CTRL 0
#if APP_MAVLINK_FLOW_CTRL
#define APP_MAVLINK_RTS_GPIO  16
#define APP_MAVLINK_CTS_GPIO  15
#endif

/* ---- TCP listener on the Tailscale VPN IP --------------------------------- */
#define APP_MAVLINK_TCP_PORT  5760

/* ---- MAVLink transport to QGroundControl (choose one) --------------------- */
#define APP_TRANSPORT_TCP     0   /* reliable, default */
#define APP_TRANSPORT_UDP     1   /* lower latency, no retransmit stalls */
#define APP_MAVLINK_TRANSPORT APP_TRANSPORT_TCP
#define APP_MAVLINK_UDP_PORT  14550

/* ---- Onboard status LED (WS2812 / addressable, single data pin) ---------- */
#define APP_STATUS_LED_ENABLE     1
#define APP_STATUS_LED_GPIO       48
#define APP_STATUS_LED_BRIGHTNESS 32   /* 0-255; raise if too dim */

/* ---- Stage-1 diagnostics (DNS/TCP/HTTP probes). Leave 0 for normal use. --- */
#define APP_ENABLE_NET_TESTS  0
