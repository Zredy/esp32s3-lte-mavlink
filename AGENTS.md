# AGENTS.md

Guidance for AI coding agents working in this repository. Read this before
changing anything. If a request conflicts with these rules, stop and ask the
human owner.

## Project in one paragraph

ESP32-S3 firmware that turns a ZTE MF831 LTE USB stick into a transparent
MAVLink telemetry link over Tailscale. The stick starts as a ZeroCD CD-ROM
(`19d2:1225`), is ejected by firmware, and re-enumerates as CDC-ECM
(`19d2:1405`). The ESP gets an LTE-backed IP, joins a tailnet with MicroLink,
and bridges TCP port `5760` on its VPN address to UART1 (`57600 8N1`), wired
to a Pixhawk/Cube TELEM port. QGroundControl connects to `<vpn-ip>:5760`.

There is no MAVLink library and no packet rewriting: bytes are forwarded
unchanged. This is a telemetry link only; the RC link remains primary.

Use at your own risk. The telemetry-only note is guidance, not a technical
restriction; anyone can modify the firmware to bypass it. The software is
provided "as is", without warranty or liability; see `LICENSE`.

- Repository: <https://github.com/Zredy/esp32s3-lte-mavlink> (public)
- License: Apache-2.0
- Framework: ESP-IDF 6.1.x, target `esp32s3`

## Rules

### 1. Back up a file before editing it

Before changing an existing file, copy its current contents to:

```
backups/<YYYY-MM-DD_HHMMSS>/<relative-path>
```

`backups/` is gitignored and must never be committed. One snapshot per file
per work session is enough; do not snapshot every keystroke. New files do not
need a backup. To undo, copy the snapshot back.

PowerShell (Windows):

```powershell
$ts = Get-Date -Format 'yyyy-MM-dd_HHmmss'
New-Item -ItemType Directory -Force "backups\$ts\main" | Out-Null
Copy-Item "main\mavlink_bridge.c" "backups\$ts\main\mavlink_bridge.c"
```

POSIX shell:

```sh
ts=$(date +%Y-%m-%d_%H%M%S)
mkdir -p "backups/$ts/main"
cp main/mavlink_bridge.c "backups/$ts/main/"
```

### 2. Do not compromise the working baseline

The baseline that has been tested on hardware is:

```
modem eject -> CDC-ECM -> DHCP (or static fallback) -> SNTP
-> Tailscale connected -> TCP 5760 listener -> UART bridge
```

A change is acceptable only if that chain still works. Build after every code
change. On hardware, re-run the checks in **Verification**. If hardware is not
available, state clearly what was verified and what was not.

Use tests where they fit. There is no unit-test suite yet, so changes to
protocol/framing logic, buffer handling, or the modem switch deserve either a
small host-side test or an explicit bench test. Keep risky behavior behind a
macro in `main/app_config.h` that defaults to the current behavior.

### 3. Keep code lean and memory use low

Target: ESP32-S3 with 512 KB internal SRAM, 2 MB PSRAM, and a 2 MB app
partition. The current image is about 843 KB (60% free); do not erode that
without a reason.

- Prefer static buffers and bounded stack use; avoid large local arrays.
- Put large or rarely used buffers in PSRAM; never allocate in a per-packet
  path.
- Reuse buffers, and keep the bridge non-blocking. A stalled TCP peer must
  never stall the UART side.
- Avoid new tasks, queues, and dependencies unless they are necessary.
- Prefer ESP-IDF/lwIP facilities over new libraries.
- Log at `INFO` for lifecycle events and `WARN`/`ERROR` for problems; do not
  log per packet.

### 4. Never expose user data or private information

This repository is public. Never commit, print, or paste into docs:

- Tailscale auth keys, machine keys, passwords, tokens, API keys.
- Real tailnet IPs, hostnames, or device names that identify the owner
  (use `100.x.y.z`, `your-node`, `drone-lte` placeholders).
- Carrier/public IPs, SIM identifiers (ICCID/IMSI/IMEI), MAC addresses,
  email addresses, personal names, or local absolute paths.
- Raw logs or screenshots that contain any of the above.

`sdkconfig` is local and gitignored. `sdkconfig.defaults` is tracked and must
stay secret-free. Before committing, inspect the staged diff and run a
targeted scan:

```sh
git diff --cached
git grep --cached -n -E 'tskey-|BEGIN .*PRIVATE KEY|C:\\Users\\|([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}'
```

If a secret was committed, treat it as leaked: remove it, rotate/revoke it,
and tell the owner. Deleting the commit or file is not enough.

### 5. Treat vendored components as upstream code

`components/microlink` and `components/iot_usbh_ecm` are pinned copies of
third-party components with two documented local patches. Keep any further
change minimal, comment it with the reason, and record it in the
**Vendored components** section below. When updating a component, re-apply the
patches and rebuild; do not assume upstream matches the vendored copy.

### 6. Bind the listener only to the VPN address

The TCP listener (`5760`) and the UDP socket (`14550`) must stay bound to the Tailscale VPN IP. Never change either to
`0.0.0.0`, the LTE-facing `192.168.0.x` address, or a port-forwarded public
address. Tailscale ACLs are the access-control boundary.

### 7. Pin versions and update deliberately

Keep ESP-IDF and component versions pinned in `main/idf_component.yml`,
`dependencies.lock`, and `sdkconfig.defaults`. Treat a version bump as a code
change: update the lockfile, rebuild, and re-run the bench checks. Do not
silently accept a newer component inside a feature commit.

### 8. Do not push without approval

Commit locally, show the owner the diff/stat, and wait for explicit approval
before `git push`. This repository is public; a pushed secret or private
detail cannot be un-published safely.

### 9. Keep documentation in sync

When behavior, wiring, configuration, dependencies, or verification steps
change, update `README.md` and this file in the same commit. A change that
makes the documentation wrong is incomplete.

### 10. Keep the repository lean

Never commit `build/`, `managed_components/`, `backups/`, firmware binaries,
logs, `sdkconfig`, or editor state. They are gitignored for a reason. Add a
new artifact to `.gitignore` before producing it, not after.

### 11. Keep logs free of private data

Log lifecycle events and counters, not payloads or identifiers. Do not log
auth keys, tailnet/public IPs, MAC addresses, SIM IDs, or full MAVLink
payloads. Serial logs are often pasted into issues and bug reports.

### 12. Keep the Apache-2.0 header

New `.c` and `.h` files start with `SPDX-License-Identifier: Apache-2.0`.
Keep the existing copyright and attribution notices in vendored components.

### 13. Back "tested" claims with hardware evidence

Distinguish host/build verification from on-device verification. Do not claim
a bench test passed without the serial log or a specific observation. If a
test was skipped because no board was available, say so.

## Boot and data flow

`app_main()` in `main/main.c` runs this sequence:

1. Initialize NVS, `esp_netif`, the default event loop, and the USB CDC host
   driver (`usbh_cdc_driver_install`, stack 4096).
2. `modem_modeswitch_start()` registers a USB host client. It watches for
   `19d2:1225` and sends the usb_modeswitch standard eject (SCSI START STOP
   UNIT `0x1E`, then `0x1B` with LoEj=1). The stick re-enumerates as
   `19d2:1405`.
3. `start_modem_netif()` creates the ECM driver (`iot_eth_new_usb_ecm`), the
   Ethernet netif (`LTE_ECM`), and the netif glue, then starts it.
4. DHCP runs. If no lease arrives within 45 s, a static fallback is applied:
   `192.168.0.2/24`, gateway/DNS `192.168.0.1`.
5. `sync_time()` starts SNTP against the IPv4 literal `162.159.200.123` and
   waits up to 30 s. Do not start Tailscale before the clock is sane.
6. `tailscale_link_start()` initializes MicroLink with the auth key/device
   name from menuconfig and starts it. A monitor task logs state, heap, and
   PSRAM every 60 s.
7. `mavlink_bridge_start()` initializes UART1 and creates the bridge task.
   The task binds TCP `5760` to the VPN IP, accepts one client, and forwards
   bytes in both directions. It drops TCP data on backpressure, closes the
   client after 15 s without client data or when Tailscale goes down, and
   rebinds if the VPN IP changes.

## Codebase map

```
.
├── AGENTS.md               agent rules and codebase map (this file)
├── CMakeLists.txt          ESP-IDF project entry; project name esp_lte_bench
├── partitions.csv          NVS 24 KB, PHY 4 KB, factory app 2 MB
├── sdkconfig.defaults      tracked, non-secret defaults (PSRAM, USB, lwIP, TLS, MicroLink)
├── dependencies.lock       resolved component versions (generated; keep in sync)
├── LICENSE                 Apache-2.0
├── README.md               user-facing documentation
├── main/
│   ├── CMakeLists.txt      component sources and REQUIRES
│   ├── idf_component.yml   pins only ESP-IDF; vendored components are local
│   ├── app_config.h        hardware/user configuration (pins, baud, IDs, port)
│   ├── main.c              app_main: boot order, ECM netif, DHCP/static, SNTP
│   ├── modem_modeswitch.c  USB host client, ZeroCD SCSI eject 1225 -> 1405
│   ├── tailscale_link.c    MicroLink lifecycle, state monitor, VPN IP helpers
│   ├── mavlink_bridge.c    UART1 setup; TCP 5760 bridge (default transport)
│   ├── mavlink_udp.c       UDP 14550 bridge (only when selected)
│   ├── mavlink_udp.h       UDP backend entry point
│   ├── mavlink_udp_logic.c pure UDP flush and peer rules (host-testable)
│   ├── mavlink_udp_logic.h UDP rule API
│   ├── mavlink_stats.c     pure MAVLink frame and heartbeat counter (shared)
│   ├── mavlink_stats.h     frame counter API
│   ├── status_led.c        WS2812 status LED: state engine, renderer (optional)
│   ├── status_led.h        status LED API
│   ├── status_led_logic.c  pure LED state model (host-testable, no ESP-IDF)
│   ├── status_led_logic.h  LED state enum and model API
│   ├── modem_modeswitch.h  start interface for the mode switch
│   ├── tailscale_link.h    start/status/IP interface
│   └── mavlink_bridge.h    bridge start interface
└── components/
    ├── microlink/          vendored MicroLink 3.2.2 + local /api/monitor patch
    └── iot_usbh_ecm/       vendored Espressif ECM 0.4.0 + local alt-setting patch
```

`build/`, `managed_components/`, `sdkconfig`, `sdkconfig.old`, `.clangd`,
`.vscode/`, and `backups/` are local and gitignored.

## Where to edit

| Change | File(s) |
|---|---|
| Pins, UART number, baud, flow control, TCP port | `main/app_config.h` |
| Modem VID/PIDs or eject sequence | `main/app_config.h` (IDs), `main/modem_modeswitch.c` (SCSI sequence) |
| Boot order, DHCP/static fallback, SNTP | `main/main.c` |
| Tailscale/MicroLink setup, log levels, status | `main/tailscale_link.c` |
| TCP listener, UART setup, bridge buffering/timeouts | `main/mavlink_bridge.c` |
| Transport choice (TCP or UDP), UDP port | `main/app_config.h` |
| UDP socket, peer learning, datagram flushing | `main/mavlink_udp.c` (timing rules in `main/mavlink_udp_logic.c`) |
| MAVLink frame or heartbeat counting | `main/mavlink_stats.c` |
| Status LED enable, GPIO, brightness | `main/app_config.h` |
| Status LED colors, patterns, state table | `main/status_led.c` |
| Which event sets which LED state | `main/main.c`, `main/tailscale_link.c`, `main/mavlink_bridge.c` (call `status_led_set()` only) |
| Component dependencies or required ESP-IDF libraries | `main/CMakeLists.txt`, `main/idf_component.yml` |
| PSRAM/flash/partition/lwIP/TLS defaults | `sdkconfig.defaults`, `partitions.csv` |
| User-facing setup, wiring, troubleshooting | `README.md` |
| Agent workflow or repository map | `AGENTS.md` |

## Architecture invariants

These are facts about the current, tested design. Verify them before changing
anything in the same area.

- **Transport is exclusive.** Exactly one of TCP or UDP is compiled in, chosen by `APP_MAVLINK_TRANSPORT`. TCP is the default; the final committed configuration must be TCP unless the owner says otherwise.
- **VPN-only listener.** The TCP socket and the UDP socket bind to the Tailscale VPN IP, never
  `0.0.0.0` and never the LTE-facing `192.168.0.x` address. Binding wider
  would expose MAVLink to the carrier network.
- **One client or peer.** TCP: `MAX_CLIENTS` is 1 and the bridge serves one socket at a
  time. QGC is the expected client.
- **Transparent bytes.** The bridge forwards data unchanged. `mavlink_scan()` in `mavlink_stats.c`
  only counts frames/heartbeats by walking frame headers; it does not validate
  CRCs and must never alter payloads.
- **UART defaults.** UART1, GPIO17 TX, GPIO18 RX, `57600 8N1`, 3-wire.
  Optional RTS/CTS uses GPIO16/15 and is compile-time selected.
- **Modem-specific switch.** The eject targets `19d2:1225` only; the ECM
  driver binds `19d2:1405` only. Other sticks may need a different sequence.
- **Ordering matters.** USB CDC host driver -> mode switch -> ECM netif ->
  DHCP/static -> SNTP -> Tailscale -> bridge.
- **SNTP uses an IPv4 literal.** The ECM interface has only link-local IPv6;
  a hostname can resolve to AAAA and stall SNTP.
- **Secrets stay out of tracked files.** `sdkconfig` holds the auth key;
  `sdkconfig.defaults` holds only defaults. The device keeps a machine key in
  NVS after first registration.
- **Status LED is optional and fail-open.** Change link state only through
  `status_led_set()` and GCS state only through `status_led_set_gcs()`. The
  displayed color is derived in `main/status_led_logic.c`; put new LED rules
  there so `tests/host/run.ps1` covers them. Never block on the LED or call the RMT driver from the
  bridge or Tailscale path. `APP_STATUS_LED_ENABLE 0` must keep building.
- **App partition is 2 MB.** `partitions.csv` and the flash-size setting in
  `sdkconfig.defaults` are tuned for this image. Re-check size after adding
  TLS, HTTP, or video code.
- **No MAVLink library, no video path.** The S3 has no H.264 encoder and its
  USB host is Full-Speed; video would need an ESP32-P4 with USB HS and
  MIPI-CSI.

## Vendored components (patched)

`components/microlink` and `components/iot_usbh_ecm` are committed copies of
third-party components with two local fixes:

- `components/microlink/src/ml_config_httpd.c` — `/api/monitor` gates WiFi
  RSSI/AP-info calls on a `WIFI_STA_DEF` netif, so the panel does not crash on
  an ECM-only build.
- `components/iot_usbh_ecm/iot_usbh_ecm.c` — selects interface alternate
  setting 1 before the packet filter/MAC requests, avoiding the CDC IN-retry
  storm on first attach.

If you update either component, re-apply these patches and rebuild. Do not
assume upstream behavior matches the vendored copy.

## Build

Prerequisites: ESP-IDF 6.1.x and a board with a real USB host port.

```sh
idf.py set-target esp32s3
idf.py menuconfig        # MicroLink V2 -> Credentials: auth key, device name
idf.py build
idf.py -p <UART_COM_PORT> flash monitor
```

Flash and monitor through the UART/COM port. The native USB port is the host
for the LTE stick.

PSRAM must match the module: `sdkconfig.defaults` assumes N16R2 (2 MB quad at
40 MHz). An N16R8 needs `CONFIG_SPIRAM_MODE_OCT=y` and
`CONFIG_SPIRAM_SPEED_80M=y`. Wrong settings cause a boot loop
(`PSRAM ID read error`).

Expected build size is roughly 870 KB for `esp_lte_bench.bin` with about 59%
free in the 2 MB app partition.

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

Host checks (no board needed):

- `powershell -ExecutionPolicy Bypass -File tests\host\run.ps1` builds and runs
  the pure logic tests with gcc in WSL. It must print `all passed`.

Bench checks:

1. Build passes with no new warnings that indicate real problems.
2. The modem reaches `19d2:1405` and DHCP (or the static fallback) succeeds.
3. Tailscale reaches `CONNECTED` and the listener binds the VPN IP.
4. QGC connects over TCP, receives heartbeat/telemetry, and downloads
   parameters.
5. UART loopback (autopilot disconnected): short GPIO17 to GPIO18, connect
   with `ncat <vpn-ip> 5760`, type a line; the disconnect counters show equal
   `tcp->uart` and `uart->tcp`.
6. Unplug/replug the LTE stick: the link recovers and QGC reconnects.
7. Power-cycle the board: the link returns in about 30 s.
8. Heap and PSRAM figures after the test are in the same range as before the
   change.
9. Status LED: white → yellow → amber → purple → green at boot; blue blink on
   QGC connect, blue solid on heartbeat, green on disconnect; red fast blink on
   a Tailscale auth failure. `APP_STATUS_LED_ENABLE 0` leaves the LED dark.

Known benign behavior:

- The first ECM attach usually resets about 6 s after link-up; the second
  attach is stable.
- `ECM MAC address not available` on the first attach is cosmetic.
- `SNTP sync wait failed` can happen if the carrier blocks UDP 123;
  Tailscale may still work.

## Common traps

- **QGC ignores the ESP link** if another link to the same vehicle system ID
  is open (for example USB). Disconnect the other link.
- **No parameters but heartbeats** usually means ESP TX -> TELEM RX, PX4 baud
  mode, or flow control is wrong.
- **`socket() failed, errno 23`** means lwIP socket exhaustion. Keep
  `CONFIG_LWIP_MAX_SOCKETS=24` or raise it deliberately.
- **`EP MPS (512) exceeds supported limit`** means a modem reports 512-byte
  bulk endpoints at Full Speed. The MF831 reports 64.
- **Comments can be stale.** `main.c` and `mavlink_bridge.h` still contain
  stage-1 wording even though the full bridge is implemented. Trust the code
  and this map, and update comments when touching those files.
- **The web panel** is served at `http://<vpn-ip>/` when enabled. It depends
  on the vendored MicroLink patch.
```
