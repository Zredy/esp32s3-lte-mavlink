# UDP Transport Design

- **Date:** 2026-12-08
- **Status:** approved in conversation (owner selections recorded below).
- **Builds on:** `feature/status-led` (the status LED overlay and bridge changes).

## Intent

Let QGroundControl reach the bridge over UDP as well as TCP. UDP gives lower
latency and no retransmission stalls on a lossy LTE link. TCP stays the
default because it is the more reliable link. The owner chose this to offer a
throughput/latency option without making it mandatory.

## Owner selections

1. **One transport at a time.** TCP or UDP, selected in `main/app_config.h`.
   Both are never active together.
2. **UDP port 14550**, QGroundControl's default UDP port.
3. **TCP is the default.** The current working setup does not change until the
   owner selects UDP.

## Goals

- Select the transport with one compile-time constant in `app_config.h`.
- With TCP selected, behavior is unchanged from `feature/status-led`.
- With UDP selected, QGC telemetry and parameter download work over Tailscale.
- Bind only to the Tailscale VPN IP, as TCP does today.
- Keep the status LED honest for both transports.

## Non-goals

- Running TCP and UDP at the same time.
- A runtime switch in menuconfig (the owner asked for `app_config.h`).
- Multiple simultaneous GCS peers over UDP.
- Any encryption beyond what Tailscale already provides.
- Any change to MAVLink frames (the bridge stays byte-transparent).

## Anti-goals

- Adding UDP must not make the TCP path slower, larger, or less reliable.
- A UDP peer must not be able to take over the link silently without a
  timeout; a stale peer is dropped after 15 s.

## Configuration (`main/app_config.h`)

```c
/* ---- MAVLink transport to QGroundControl (choose one) --------------------- */
#define APP_TRANSPORT_TCP    0
#define APP_TRANSPORT_UDP    1
#define APP_MAVLINK_TRANSPORT APP_TRANSPORT_TCP
#define APP_MAVLINK_UDP_PORT  14550
```

`APP_MAVLINK_TCP_PORT` (5760) stays as it is.

## Behavior

### TCP (default)

Unchanged. One client, non-blocking, 15 s idle timeout, drops on backpressure.

### UDP

- One UDP socket bound to the VPN IP on `APP_MAVLINK_UDP_PORT`.
- **Peer learning:** the source address of the first datagram becomes the
  peer. Replies go to that address. A later datagram from a different address
  replaces the peer (last sender wins). A peer silent for 15 s is dropped.
- **Pixhawk → QGC:** UART bytes are grouped into datagrams. A datagram is sent
  when it reaches 1024 bytes or after 5 ms with no new UART bytes. 1024 bytes
  keeps datagrams under the ~1280-byte Tailscale MTU so IP fragmentation is
  avoided. Sends are non-blocking; a failed send is counted and dropped, never
  retried.
- **QGC → Pixhawk:** each received datagram is written to the UART, as TCP
  does today.
- **Heartbeat:** the bridge counts MAVLink heartbeats from the UART stream, as
  it does for TCP. Frame loss on UDP does not change this.

### Status LED mapping

- Peer present (datagram seen within 15 s): `status_led_set_gcs(true, …)`.
- Peer dropped: `status_led_set_gcs(false, false)`.
- The MAVLink-active overlay still depends on heartbeats, exactly as in the TCP
  path. The 3 s heartbeat timeout is unchanged.

## Pure logic (host-tested)

`main/mavlink_udp_logic.c` / `.h`, no ESP-IDF dependencies:

- `udp_should_flush(len, idle_ms)`: true when `len >= 1024` or `idle_ms >= 5`.
- `udp_peer_expired(last_rx_ms, now_ms)`: true when `now_ms - last_rx_ms > 15000`.
- `udp_peer_accept(peer, src)`: replaces the peer when the source differs.

## Risks and unknowns

- **QGC behavior on a UDP link:** QGC's UDP link is listener-first. The setup
  is QGC local port 14550 with remote host = ESP tailnet IP:14550. Whether QGC
  sends a heartbeat right after connecting is unverified and is the first bench
  check.
- **lwIP UDP over the MicroLink netif:** should work because TCP does; verify
  on the bench.
- **Loss:** UDP drops packets with no retransmission. MAVLink tolerates this
  (QGC shows link quality), but parameter download will take longer or retry
  more on a lossy link.
- **Peer hijack:** a second tailnet device could send datagrams and take over
  the peer. Tailscale ACLs are the access control, as for TCP.

## Verification

- Host tests for the three pure functions.
- Build with `APP_MAVLINK_TRANSPORT = TCP` (must match the current build) and
  with `UDP`.
- Bench, TCP: unchanged from the status LED bench checks.
- Bench, UDP: QGC connects, parameters download, LED goes blue on the first
  datagram and back to green after the peer times out.
- Bench, UDP: LTE unplug/replug recovers and QGC reconnects.
- Bench, UDP: a 10-minute session with no lag spikes; compare packet loss and
  latency against TCP.
- Confirm the Tailscale MTU assumption (1280) on the device.
