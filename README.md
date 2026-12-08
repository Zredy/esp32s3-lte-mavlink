# ESP32-S3 LTE MAVLink Bridge (Tailscale)

An ESP32-S3 turns a ZTE MF831 LTE USB stick into a transparent MAVLink
telemetry link for QGroundControl, reachable from anywhere through Tailscale.
The flight controller talks MAVLink over a UART; the ESP bridges it to a TCP
port on its Tailscale VPN address. No public IP, no port forwarding, no VPS.

**Why this exists.** I wanted a usable LTE telemetry link from cheap parts — an
ESP32-S3 and a second-hand LTE USB stick — for around €10 for the whole link.
Serial LTE modules are easier to use, but they cap throughput well below the
S3's USB OTG host. That extra headroom is why a camera feed is on the roadmap
(not implemented); for real H.264 video, an ESP32-P4 is the right next step.

> **Telemetry only.** This is not a control link. Keep the RC link primary.
> LTE latency and jitter make this unsuitable for manual flight or arming.
> Only use case would be autonomous missions where realtime controls are not **mandatory** but only a **safety reason**

## Features

- USB host driver for ZTE ZeroCD modems: **19d2:1225 → SCPI eject → 19d2:1405
  (CDC-ECM)** performed in firmware.
- CDC-ECM network interface, DHCP, and a static-IP fallback.
- SNTP time sync (required by TLS and WireGuard handshakes).
- **Tailscale** on the ESP via [MicroLink](https://github.com/fugo101/microlink)
  (ts2021, WireGuard, DISCO/STUN, DERP), no WiFi required.
- TCP (default) or UDP listener on the VPN IP only: `100.x.y.z:5760` or `:14550`.
- Transparent Pixhawk ↔ TCP bridge (no MAVLink parsing).
- Non-blocking TCP with backpressure dropping; dead-client reaping; automatic
  listener rebind when Tailscale reconnects.
- User-tunable hardware settings in one file: `main/app_config.h`.

## Architecture

```
 ┌──────────────┐   UART 57600 8N1   ┌─────────────────────────────┐
 │ Pixhawk /    │  TX ────────────▶  │  ESP32-S3                   │
 │ Cube Orange  │  RX ◀────────────  │                             │
 │ TELEM2       │  GND ────────────  │  UART1 ◀─▶ TCP 5760         │
 └──────────────┘                    │       │                     │
                                     │  lwIP + MicroLink/WireGuard │
                                     │       │                     │
                                     │  USB host ◀─ CDC-ECM ──┐    │
                                     └───────┼────────────────┼────┘
                                             │                │
                                      Tailscale (TCP)    ZTE MF831
                                             │            LTE stick
                                             ▼
                                     ┌────────────────┐
                                     │ Laptop / QGC   │
                                     │ TCP 100.x.y.z  │
                                     │      :5760     │
                                     └────────────────┘
```

The ESP appears on your tailnet as a normal device. QGroundControl connects to
its `100.x.y.z:5760` TCP endpoint; packets are bridged byte-for-byte to the
autopilot's TELEM port.

## Hardware

### Tested setup

| Part | Notes |
|---|---|
| ESP32-S3 dev board | 16 MB flash, **2 MB PSRAM (N16R2)**, USB host port, USB-UART bridge port |
| ZTE MF831 LTE stick | USB ID `19d2:1225` (CD-ROM) → `19d2:1405` (CDC-ECM), SIM with data |
| Pixhawk Cube Orange | PX4, TELEM2, 57600 8N1 |
| QGroundControl | TCP link to the ESP's tailnet IP |

Other ESP32-S3 boards work if they expose a real USB host port and at least
2 MB PSRAM (MicroLink can run without PSRAM with reduced settings). Other
MAVLink autopilots work with the matching serial parameters.

### Wiring

**Modem** — plug the MF831 into the board's **USB host** port. The stick is
bus-powered at 500 mA (2.5 W); the port must supply it. The ESP32-S3's native
USB port is used for the modem, so **flash and monitor through the UART/COM
port**, not the native USB port.

**Pixhawk** — Cube/Pixhawk 6-pin TELEM connector:

| Pin | Signal | Connect to |
|---|---|---|
| 1 | +5 V | **Do not connect** |
| 2 | TX (out) | ESP GPIO18 (RX) |
| 3 | RX (in) | ESP GPIO17 (TX) |
| 4 | CTS | optional, ESP GPIO15 |
| 5 | RTS | optional, ESP GPIO16 |
| 6 | GND | ESP GND |

UART settings: **57600 8N1, 3-wire** by default. TX/RX must be crossed.

Optional hardware flow control: set `APP_MAVLINK_FLOW_CTRL 1` in
`main/app_config.h`, wire RTS/CTS as above, and enable flow control on the
autopilot port.

## Software stack

- **ESP-IDF 6.1.x** (MicroLink requires ESP-IDF 6.x).
- **MicroLink v3** + `wireguard_lwip` + `cJSON`.
- **Espressif USB host / CDC / ECM / `iot_eth`** components.
- lwIP, mbedTLS, FreeRTOS.

### Libraries and dependencies

| Library / component | Version | Role |
|---|---|---|
| ESP-IDF | 6.1.1 | Framework (lwIP, mbedTLS, FreeRTOS) |
| MicroLink (`components/microlink`, vendored) | 3.2.2 | Tailscale client (ts2021, DERP, DISCO/STUN) |
| `fugo101/wireguard_lwip` | 1.0.5 | WireGuard data plane |
| `iot_usbh_ecm` (`components/iot_usbh_ecm`, vendored) | 0.4.0 | CDC-ECM USB host driver |
| `espressif/iot_usbh_cdc` | 3.1.1 | USB CDC host class |
| `espressif/iot_eth` | 1.1.0 | Ethernet driver / netif glue |
| `espressif/usb` | 1.6.1 | USB Host Library (ESP-IDF >= 6.0) |
| `espressif/cjson` | 1.7.19~2 | JSON for the Tailscale control plane |
| `espressif/cmake_utilities` | 1.4.1 | Build helpers |
| `espressif/led_strip` | 3.0.3 | WS2812 status LED (RMT backend) |
| lwIP, mbedTLS, FreeRTOS | bundled with ESP-IDF | TCP/IP, TLS/crypto, RTOS |

No MAVLink library is used: the bridge is a transparent byte stream between
TCP and the UART. PX4/ArduPilot and QGroundControl are external projects.

Vendored components and patches:

- `components/microlink` — MicroLink v3.2.2, with the `/api/monitor` WiFi-RSSI
  guard (opening the web panel on a WiFi-less/ECM-only build no longer panics).
- `components/iot_usbh_ecm` — Espressif ECM driver v0.4.0, with the interface
  alternate setting selected **before** the packet filter/MAC requests to stop
  the CDC IN-retry storm on the first attach.

Both are committed so the project builds out of the box; their licenses are
included. If you update them, reapply these two patches (see the source
comments).

## Repository layout

```
CMakeLists.txt
partitions.csv             2 MB app partition
sdkconfig.defaults         non-secret defaults (PSRAM, USB, Tailscale, lwIP)
main/
  app_config.h             pins, baud, TCP port, modem IDs
  main.c                   boot, modem netif, DHCP, SNTP, start tasks
  modem_modeswitch.c       ZeroCD SCSI eject (1225 -> 1405)
  tailscale_link.c         MicroLink lifecycle + status
  mavlink_bridge.c         TCP 5760 <-> UART bridge
components/                vendored, patched third-party components
```

## Build

Prerequisites: ESP-IDF 6.1.x, a board with a USB host port.

```bash
idf.py set-target esp32s3
idf.py menuconfig          # optional; see Configuration
idf.py build
idf.py -p <UART_COM_PORT> flash monitor
```

In VS Code: select target `esp32s3`, select the **UART** COM port (not the
native USB port), Build / Flash / Monitor.

### PSRAM

`sdkconfig.defaults` is set for an **N16R2** module: 2 MB quad PSRAM at 40 MHz.
For an **N16R8** module use octal/80 MHz:

```ini
CONFIG_SPIRAM_MODE_OCT=y
CONFIG_SPIRAM_SPEED_80M=y
```

Wrong PSRAM settings cause a boot loop (`PSRAM ID read error`); revert to the
correct mode. A board without PSRAM can run MicroLink with a reduced H2 buffer
and peer count, but this project assumes PSRAM for headroom.

## Configuration

### Hardware: `main/app_config.h`

| Define | Default | Meaning |
|---|---|---|
| `APP_MODEM_VID` / `APP_MODEM_PID` | `0x19D2` / `0x1405` | ECM personality to bind |
| `APP_MODEM_CDROM_PID` | `0x1225` | ZeroCD personality to eject |
| `APP_MAVLINK_UART` | `UART_NUM_1` | UART for the autopilot |
| `APP_MAVLINK_TX_GPIO` / `RX_GPIO` | `17` / `18` | UART pins |
| `APP_MAVLINK_BAUD` | `57600` | Must match the autopilot port |
| `APP_MAVLINK_FLOW_CTRL` | `0` | 0 = 3-wire; 1 = RTS/CTS |
| `APP_MAVLINK_TCP_PORT` | `5760` | GCS listener port (TCP) |
| `APP_MAVLINK_TRANSPORT` | `APP_TRANSPORT_TCP` | `APP_TRANSPORT_TCP` (default) or `APP_TRANSPORT_UDP` |
| `APP_MAVLINK_UDP_PORT` | `14550` | GCS port when UDP is selected |
| `APP_ENABLE_NET_TESTS` | `0` | Stage-1 DNS/TCP/HTTP diagnostics |

### Tailscale credentials

In `idf.py menuconfig` → **MicroLink V2 Configuration → Credentials**:

- **Tailscale Auth Key** — generate a reusable key at
  <https://login.tailscale.com/admin/settings/keys>.
- **Device Name** — e.g. `drone-lte`.

The key is written to your local `sdkconfig` (ignored). Do not put it in
`sdkconfig.defaults`. After the first successful registration the device keeps
a machine key in NVS; you can revoke the auth key and the node stays on the
tailnet. Erasing NVS/flash requires a new auth key.

Optional: enable the MicroLink web panel (`CONFIG_ML_ENABLE_CONFIG_HTTPD=y`,
`CONFIG_ML_CONFIG_HTTPD=y`). It is served at `http://<tailnet-ip>/`.

### PX4 (Cube Orange)

Assign a MAVLink instance to the TELEM port, then set its baud and mode, and
reboot:

```
MAV_1_CONFIG    = TELEM 2
MAV_1_MODE      = Normal
MAV_1_RATE      = 0
MAV_1_FLOW_CTRL = 0        # force off for 3-wire
SER_TEL2_BAUD   = 57600
```

If TELEM2 is the companion port, it defaults to **Onboard / 921600 / flow
control**, which produces no usable stream at 57600 — change all of the above.
For TELEM1 use `MAV_0_CONFIG=TELEM 1`, `MAV_0_MODE=Normal`,
`MAV_0_FLOW_CTRL=0`, `SER_TEL1_BAUD=57600`.

### ArduPilot

```
SERIAL2_PROTOCOL = 2      # MAVLink2
SERIAL2_BAUD     = 57     # 57600
BRD_SER2_RTSCTS  = 0
```

(Use the SERIALx matching your TELEM port.)

### QGroundControl

Add a **TCP** comm link (the default transport):

- Host: the ESP's tailnet address (`100.x.y.z`, shown in the serial log and the
  Tailscale admin console)
- Port: `5760`

To use UDP instead, set `APP_MAVLINK_TRANSPORT` to `APP_TRANSPORT_UDP` in
`main/app_config.h`, rebuild, and add a **UDP** comm link:

- Local port: `14550`
- Remote host: the ESP's tailnet address, port `14550`

Only one transport is active at a time. UDP has no connection setup, so the ESP
replies to whichever QGC sent the most recent datagram, and drops it after 15 s
of silence.

QGC keeps **one telemetry link per vehicle system ID**. If the Pixhawk is also
connected over USB, QGC may stay on the USB link and ignore the ESP link;
disconnect the USB/other link first.

## Status LED

The onboard RGB LED (WS2812 on **GPIO48** on the ESP32-S3-DevKitC-1) shows how
far the link has got, so you can diagnose it without a PC:

| LED | Meaning |
|---|---|
| White pulse | Booting |
| Yellow blink | Waiting for the LTE modem (`19d2:1405`) |
| Amber pulse | Modem attached, waiting for DHCP / time sync |
| Purple pulse | Connecting to Tailscale |
| Green solid | Tailscale up, no GCS connected |
| Blue blink | QGroundControl connected, no heartbeat yet |
| Blue solid | Autopilot heartbeats flowing (back to blue blink after 3 s without one) |
| Red fast blink | Fault (Tailscale auth/error, or static IP failed) |

Settings are in `main/app_config.h`:

```c
#define APP_STATUS_LED_ENABLE     1    /* 0 turns the LED off completely */
#define APP_STATUS_LED_GPIO       48   /* data pin; change for other boards */
#define APP_STATUS_LED_BRIGHTNESS 32   /* 0-255 */
```

The LED is optional: with `APP_STATUS_LED_ENABLE 0`, or if the LED fails to
initialize, the firmware runs exactly the same without it.

## How it works

1. The stick enumerates as `19d2:1225` (CD-ROM). `modem_modeswitch.c` opens the
   mass-storage interface and sends the usb_modeswitch standard eject sequence.
2. The stick re-enumerates as `19d2:1405` (CDC-ECM); `iot_usbh_ecm` binds it.
3. DHCP gives the ESP `192.168.0.x`; if the stick's DHCP server does not answer
   within 45 s, a static `192.168.0.2/24` fallback is applied.
4. SNTP sets the clock (TLS and WireGuard need sane time).
5. MicroLink joins the tailnet; the ESP gets a `100.x.y.z` address.
6. `mavlink_bridge.c` listens on the VPN IP:5760 and bridges bytes to UART1.
7. QGC connects over Tailscale and receives MAVLink.

The first ECM attach normally drops off the bus about 6 s after link-up (the
ZTE firmware re-enumerates once); the second attach is stable. Expect ~30 s from
power-on to a usable link.

## Verification

Serial log, in order:

```
zero_cd: Sending standard eject: eject (0x1B)
iot_usbh_ecm: Setting interface alternate setting to 1
Got DHCP lease: ip 192.168.0.x ...
time synced: 20xx-...
tailscale: state -> CONNECTED, VPN IP 100.x.y.z
mavlink_tcp: UART1 ready: TX=GPIO17 RX=GPIO18 57600 8N1 (3-wire)
mavlink_tcp: listening on 100.x.y.z:5760
```

QGC side: vehicle heartbeat, telemetry, parameter download. The ESP logs
`client connected`, a 10 s `status:` line, and on disconnect
`client disconnected (tcp->uart ..., uart->tcp ..., mavlink frames ..., heartbeats ...)`.

UART loopback test (autopilot disconnected): short GPIO17 to GPIO18, connect
with `ncat 100.x.y.z 5760`, type a line; the disconnect counters should show
equal `tcp->uart` and `uart->tcp`.

## Troubleshooting

| Symptom | Cause / fix |
|---|---|
| Stays at `19d2:1225`, never `1405` | The ZeroCD eject did not take. Check the VID/PID in `app_config.h`; other sticks may need a different switch sequence. |
| `EP MPS (512) exceeds supported limit` | A modem reporting 512-byte bulk endpoints at Full Speed on the S3. The MF831 reports 64. Use a compatible stick or an ESP32-P4 (HS host). |
| No DHCP lease | The stick's DHCP server did not answer; the static fallback should kick in. If the LTE session is down (SIM/data/signal), no code change helps — check the stick's LED/web UI at `192.168.0.1`. |
| `SNTP sync wait failed` | The carrier may block UDP 123. Tailscale can still work; the firmware uses an IPv4 NTP literal and a 30 s wait. |
| `socket() failed, errno 23` / httpd accept errors | lwIP socket exhaustion. `CONFIG_LWIP_MAX_SOCKETS=24` is set; keep it or raise it. |
| Web panel reboots the ESP | The vendored MicroLink patch is missing. Ensure `components/microlink` is used. |
| QGC connects but no parameters | QGC's requests are not reaching the FC. Check ESP TX→TELEM RX, PX4 baud/mode, and flow control. The 10 s status line shows `tcp->uart` and heartbeats. |
| QGC ignores the ESP link | A USB/other telemetry link to the same vehicle is already open. Disconnect it. |
| First boot error: `ECM MAC address not available` | Cosmetic: the link-up notification arrives just before the MAC is parsed on the first (doomed) attach. |
| Link drops when the modem is touched | USB power/retention. Secure the connector and verify 5 V/500 mA at the host port. |

## Known limitations

- **No video.** The ESP32-S3 has no H.264 encoder and its USB host is
  Full-Speed; this project is telemetry only. For video, an ESP32-P4 (HS USB +
  MIPI-CSI + hardware H.264) is the right platform.
- **One transport at a time.** TCP (default, reliable) or UDP (lower latency,
  no retransmission stalls); UDP is not yet verified on hardware.
- **One GCS client** at a time.
- **Telemetry, not control.** Do not arm or fly over LTE.
- Tested with the ZTE MF831; other ZTE sticks may use a different switch
  sequence or land in RNDIS (`1403`) instead of ECM.
- MicroLink is a third-party, fast-moving component; pin/verify versions when
  updating.

## Security

- Traffic is encrypted by Tailscale (WireGuard); the listener binds only to the
  VPN IP, never the LTE-facing `192.168.0.x` interface.
- No credentials are stored in this repository. `sdkconfig` is ignored.
- Do not expose port 5760 (TCP) or 14550 (UDP) outside the tailnet. Use Tailscale ACLs to limit which
  devices may reach the drone.
- Revoke the auth key after the node registers; the machine key keeps it
  online.

## Credits and license

- Project code: **Apache-2.0** (see `LICENSE`).
- [MicroLink](https://github.com/fugo101/microlink) — MIT.
- [Espressif esp-iot-solution](https://github.com/espressif/esp-iot-solution)
  USB/CDC/ECM components — Apache-2.0.
- PX4, ArduPilot and QGroundControl are separate projects with their own
  licenses.

This project is not affiliated with ZTE, Tailscale, Espressif, PX4, ArduPilot or
QGroundControl.
