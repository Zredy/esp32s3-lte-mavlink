# UDP Transport Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans (native, chosen previously) to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Let QGroundControl use UDP port 14550 as an alternative to TCP 5760, selected in `app_config.h`, with TCP as the default.

**Architecture:** One transport is compiled in, chosen by `APP_MAVLINK_TRANSPORT`. The UDP backend lives in its own file. Its timing and peer rules are pure functions so they can be tested on the host.

**Tech Stack:** ESP-IDF 6.1.x, lwIP sockets over the MicroLink netif, existing host test harness (`tests/host/run.ps1`).

**Spec:** `docs/superpowers/specs/2026-12-08-udp-transport-design.md`

## Global Constraints

- `APP_MAVLINK_TRANSPORT` defaults to `APP_TRANSPORT_TCP`; `APP_MAVLINK_UDP_PORT` is `14550`.
- With TCP selected, the code path and behavior are unchanged.
- UDP socket binds the Tailscale VPN IP only, never `0.0.0.0` or the LTE address.
- UDP datagram payload limit is 1024 bytes; flush after 5 ms of UART silence.
- Peer timeout is 15 s; heartbeat timeout for the LED stays 3 s.
- No dynamic allocation after init; static buffers only.
- New `.c`/`.h` files carry `SPDX-License-Identifier: Apache-2.0`.
- Do not push and do not merge without approval.

## Review Focus

- **Peer hijack:** a new source address replaces the peer; a silent peer is dropped after 15 s, so a stale peer never receives data forever.
- **Idle flush:** UART bytes sitting in the buffer are flushed after 5 ms even when no further bytes arrive, so telemetry is not held back.
- **Oversized writes:** a burst larger than 1024 bytes is split into several datagrams, never one oversized datagram.
- **Send failure:** a failed `sendto` is dropped and counted; the loop continues.
- **Transport switch:** the build with TCP selected must produce the same behavior as before this change.

---

### Task 1: Transport configuration

**Files:**
- Modify: `main/app_config.h`
- Modify: `main/mavlink_bridge.c`

**Interfaces:**
- Produces: `APP_TRANSPORT_TCP`, `APP_TRANSPORT_UDP`, `APP_MAVLINK_TRANSPORT`, `APP_MAVLINK_UDP_PORT`.
- Consumes: existing `mavlink_bridge_start(void)`.

- [ ] **Step 1: Add the config block** to `main/app_config.h` after the TCP port block:

```c
/* ---- MAVLink transport to QGroundControl (choose one) --------------------- */
#define APP_TRANSPORT_TCP    0
#define APP_TRANSPORT_UDP    1
#define APP_MAVLINK_TRANSPORT APP_TRANSPORT_TCP
#define APP_MAVLINK_UDP_PORT  14550
```

- [ ] **Step 2: Dispatch in `mavlink_bridge_start()`.** After the UART init succeeds, start the TCP task when `APP_MAVLINK_TRANSPORT == APP_TRANSPORT_TCP`, otherwise call the UDP backend's start function (Task 4). The TCP code keeps its current behavior.

- [ ] **Step 3: Verify.** Build with TCP selected (default). Expected: the build passes and the image size matches the current status-LED build within a few hundred bytes.

- [ ] **Step 4: Commit** `feat: add transport selection config (TCP default)`.

---

### Task 2: Pure UDP logic (host-tested)

**Files:**
- Create: `main/mavlink_udp_logic.h`
- Create: `main/mavlink_udp_logic.c`
- Create: `tests/host/mavlink_udp_logic_test.c`
- Modify: `tests/host/run.ps1`

**Interfaces:**
- Produces:
  - `bool udp_should_flush(size_t len, uint32_t idle_ms);` (true when `len >= 1024` or `idle_ms >= 5`)
  - `bool udp_peer_expired(uint32_t last_rx_ms, uint32_t now_ms);` (true when `now_ms - last_rx_ms > 15000`)
  - `typedef struct { uint32_t addr; uint16_t port; bool valid; } udp_peer_t;`
  - `bool udp_peer_accept(udp_peer_t *peer, uint32_t addr, uint16_t port);` (returns true when the peer changed)

- [ ] **Step 1: Write the failing host tests** covering: flush at exactly 1024 bytes, no flush at 1023 bytes and 4 ms idle, flush at 5 ms idle, expiry at 15001 ms but not 15000, peer replaced on a new source, peer unchanged on the same source.

- [ ] **Step 2: Run** `tests\host\run.ps1` (extend it to compile the new test). Expected: compile failure, because the module does not exist yet.

- [ ] **Step 3: Implement** the three functions in `mavlink_udp_logic.c` with no ESP-IDF includes.

- [ ] **Step 4: Run** the host tests. Expected: `all passed`.

- [ ] **Step 5: Commit** `feat: add host-tested UDP flush and peer logic`.

---

### Task 3: UDP bridge backend

**Files:**
- Create: `main/mavlink_udp.c`
- Create: `main/mavlink_udp.h`
- Modify: `main/CMakeLists.txt` (add `mavlink_udp.c` and `mavlink_udp_logic.c` to `SRCS`)
- Modify: `main/mavlink_bridge.c` (the UART init and scan helpers must be reachable from both backends; expose them through `mavlink_bridge.h` if needed)

**Interfaces:**
- Consumes: `udp_should_flush`, `udp_peer_expired`, `udp_peer_accept` (Task 2); `status_led_set_gcs()` (status LED branch).
- Produces: `esp_err_t mavlink_udp_start(void);`

- [ ] **Step 1: Implement the backend task:**
  - Bind a UDP socket to `tailscale_link_ip()` on `APP_MAVLINK_UDP_PORT`. Wait for the VPN IP, as the TCP listener does.
  - Pixhawk → peer: buffer UART bytes in a static 1024-byte buffer. When `udp_should_flush` is true, `sendto` the peer and clear the buffer. Split bursts so no datagram exceeds 1024 bytes.
  - Peer → UART: `recvfrom` with a short timeout, call `udp_peer_accept`, and write the payload to the UART.
  - On a new peer: call `status_led_set_gcs(true, false)`. On expiry: `status_led_set_gcs(false, false)`.
  - Count frames and heartbeats with the existing `mavlink_scan()`, as TCP does.
- [ ] **Step 2: Verify the build** with `APP_MAVLINK_TRANSPORT = APP_TRANSPORT_UDP`. Expected: builds with no warnings.
- [ ] **Step 3: Verify the build** with TCP selected again. Expected: builds, and the UDP file is excluded from behavior.
- [ ] **Step 4: Commit** `feat: add UDP MAVLink backend`.

---

### Task 4: Docs

**Files:**
- Modify: `README.md`
- Modify: `AGENTS.md`

- [ ] **Step 1: README.** Add a transport table (TCP default, UDP option), the QGC UDP link setup (local port 14550, remote host = ESP tailnet IP:14550), and the note that UDP trades reliability for latency.
- [ ] **Step 2: AGENTS.md.** Update invariant 6 (bind only to the VPN address) to cover both TCP and UDP. Add `mavlink_udp.c`, `mavlink_udp.h`, `mavlink_udp_logic.c`, `mavlink_udp_logic.h` to the codebase map and to the Where-to-edit table. Update the expected build size after measuring.
- [ ] **Step 3: Commit** `docs: document UDP transport`.

---

### Task 5: Bench verification (owner, on hardware)

- [ ] TCP default: same behavior as the status-LED bench checks.
- [ ] UDP: QGC connects; parameters download; LED goes blue on the first datagram and back to green after the peer times out.
- [ ] UDP: LTE unplug/replug recovers and QGC reconnects.
- [ ] UDP: a 10-minute session shows no lag spikes; record packet loss and latency next to TCP.
- [ ] Confirm the Tailscale MTU assumption of about 1280 bytes on the device.

---

## Handoff

- **Spec:** `docs/superpowers/specs/2026-12-08-udp-transport-design.md`
- **Plan:** `docs/superpowers/plans/2026-12-08-udp-transport.md`
- **Branch:** `feature/udp-transport` (cut from `feature/status-led`). Not merged, not pushed.
