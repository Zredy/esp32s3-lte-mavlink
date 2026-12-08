# Status LED — Design

- **Date:** 2026-12-08
- **Status:** approved in conversation; hardware confirmed as an addressable
  RGB LED (NeoPixel / WS2812) on GPIO48.
- **Supersedes:** none.

## Intent

Use the onboard RGB LED as a self-contained status display for the LTE
MAVLink bridge: boot progress, LTE/network, Tailscale, GCS connection, MAVLink
flow, and faults. The purpose is to diagnose “how far did it get?” without
connecting a PC.

## Goals

- Show the current stage with one clear color/pattern.
- Keep the feature optional and board-adaptable through `main/app_config.h`.
- Never affect the modem, Tailscale, TCP, or UART data path.
- Fail open: a missing, wrong, or failed LED must not stop the firmware.
- Stay lean: one LED, one small task, bounded memory.

## Non-goals

- No LED animations beyond status indication.
- No discrete 3-pin RGB support in this version (hardware is WS2812).
- No web/API or telemetry changes.
- No new persistent configuration; the constants are compile-time.

## Constraints

- ESP32-S3, ESP-IDF 6.1.x, 2 MB PSRAM, 2 MB app partition.
- The LED is a single-wire WS2812 on GPIO48, GRB order, one pixel.
- The bridge task has priority 4; the LED task must stay below it and never
  block on the network.
- `sdkconfig` stays local; no credentials or private data are involved.

## Approaches considered

1. **Espressif `espressif/led_strip` 3.0.3 with the RMT backend (chosen).**
   Official, tested WS2812 timing, small API, Apache-2.0, compatible with
   ESP-IDF 6.1. Adds one pinned managed component.
2. **In-repo minimal RMT driver.** No new dependency, but more custom timing
   code to write and maintain. Rejected for now because the official component
   is smaller in source and lower risk.
3. **Three-channel LEDC PWM.** Only for discrete RGB LEDs, not the confirmed
   WS2812 hardware. Rejected.

## Configuration

In `main/app_config.h`:

```c
/* ---- Onboard status LED (WS2812 / addressable, single data pin) ---- */
#define APP_STATUS_LED_ENABLE     1
#define APP_STATUS_LED_GPIO       48
#define APP_STATUS_LED_BRIGHTNESS 32   /* 0-255; raise if too dim */
```

- `ENABLE 0` compiles the module to no-ops and leaves the GPIO untouched.
- `GPIO` is the data line; GPIO48 is the ESP32-S3-DevKitC-1 default.
- `BRIGHTNESS` scales all colors; 0 turns the LED off.

## States

| State | Color | Pattern |
|---|---|---|
| `STATUS_LED_BOOT` | white | slow pulse |
| `STATUS_LED_MODEM_WAIT` | yellow | slow blink |
| `STATUS_LED_NET_WAIT` | amber | slow pulse |
| `STATUS_LED_TS_CONNECTING` | purple | slow pulse |
| `STATUS_LED_TS_UP` | green | solid |
| `STATUS_LED_GCS_CONNECTED` | blue | slow blink |
| `STATUS_LED_MAVLINK_ACTIVE` | blue | solid |
| `STATUS_LED_ERROR` | red | fast blink |

The progression is linear: green means the VPN is up but no GCS; blue blink
means a GCS TCP client is attached; blue solid means MAVLink heartbeats are
flowing; red means a fault.

## Module

- `main/status_led.h`
  - `typedef enum { ... } status_led_state_t;`
  - `esp_err_t status_led_init(void);`
  - `void status_led_set(status_led_state_t state);`
- `main/status_led.c`
  - Owns the `led_strip_handle_t`.
  - Creates one render task (stack 2048, priority 3, 20 ms tick).
  - `status_led_set()` stores the state atomically and notifies the task.
  - The task maps state to color/pattern and refreshes only when the rendered
    value changes.
  - No dynamic allocation after init.

## Integration

- `main.c`: initialize early; publish BOOT, MODEM_WAIT, NET_WAIT, and
  TS_CONNECTING at the existing stage boundaries.
- `tailscale_link.c`: publish TS_CONNECTING while connecting/registering,
  TS_UP on CONNECTED, ERROR on AUTH_FAILED/ERROR.
- `mavlink_bridge.c`: publish GCS_CONNECTED on accept, MAVLINK_ACTIVE on the
  first heartbeat, and TS_UP on disconnect while Tailscale is still up.

## Failure behavior

- If `APP_STATUS_LED_ENABLE` is 0, all calls are no-ops.
- If `led_strip_new_rmt_device()` or task creation fails, log one warning and
  continue; the bridge is unaffected.
- If a refresh fails, stop trying and log once.

## Verification

- Build with the LED enabled and disabled.
- Visual sequence from power-on through Tailscale connected.
- QGC attach: blue blink, then blue solid on heartbeat; disconnect returns to
  green.
- Tailscale auth failure: red fast blink.
- QGC telemetry, parameter download, UART loopback, and heap/PSRAM figures are
  unchanged.
