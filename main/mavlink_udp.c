/*
 * UDP MAVLink backend: Pixhawk UART <-> one QGroundControl peer over UDP.
 *
 *   Pixhawk --UART1--> datagrams (<=1024 B, or 5 ms idle) --UDP--> peer
 *   peer --UDP--> UART1 --> Pixhawk
 *
 * The peer is learned from the source of the first datagram and expires after
 * 15 s of silence. The socket binds to the Tailscale VPN IP only.
 *
 * Compiled only when APP_MAVLINK_TRANSPORT is APP_TRANSPORT_UDP.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "app_config.h"

#if APP_MAVLINK_TRANSPORT == APP_TRANSPORT_UDP

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/uart.h"
#include "esp_log.h"

#include "lwip/sockets.h"

#include "mavlink_bridge.h"
#include "mavlink_stats.h"
#include "mavlink_udp.h"
#include "mavlink_udp_logic.h"
#include "status_led.h"
#include "tailscale_link.h"

#define UDP_PORT          APP_MAVLINK_UDP_PORT
#define UDP_UART          APP_MAVLINK_UART
#define UDP_RX_MAX        1280  /* fits inside the Tailscale MTU */
#define STATUS_PERIOD_MS  10000

static const char *TAG = "mavlink_udp";

static uint8_t s_tx[UDP_FLUSH_BYTES];
static size_t s_tx_len;
static uint32_t s_last_uart_ms;
static uint8_t s_uart_buf[UDP_FLUSH_BYTES];
static uint8_t s_rx[UDP_RX_MAX];

static void flush_to_peer(int fd, const udp_peer_t *peer, uint64_t *sent, uint64_t *dropped)
{
    if (s_tx_len == 0) {
        return;
    }
    if (!peer->valid) {
        /* No peer yet: discard rather than send stale telemetry later. */
        s_tx_len = 0;
        return;
    }

    struct sockaddr_in dst = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = peer->addr,
        .sin_port = peer->port,
    };
    ssize_t w = sendto(fd, s_tx, s_tx_len, 0, (struct sockaddr *)&dst, sizeof(dst));
    if (w == (ssize_t)s_tx_len) {
        (*sent)++;
    } else {
        (*dropped)++;
    }
    s_tx_len = 0;
}

static int open_socket(uint32_t vpn_ip)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        ESP_LOGE(TAG, "socket failed, errno %d", errno);
        return -1;
    }

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(UDP_PORT),
        /* tailscale_link_ip() is host order; sockaddr wants network order */
        .sin_addr.s_addr = htonl(vpn_ip),
    };
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "bind to VPN IP failed, errno %d", errno);
        close(fd);
        return -1;
    }

    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    return fd;
}

static void udp_task(void *arg)
{
    (void)arg;

    int fd = -1;
    uint32_t bound_ip = 0;
    udp_peer_t peer = {0};
    uint32_t last_rx_ms = 0;
    mavlink_stats_t mav = {0};
    uint64_t hb_seen = 0;
    uint32_t last_hb_ms = 0;
    bool mavlink_active = false;
    uint64_t sent = 0;
    uint64_t dropped = 0;
    uint64_t peer_to_uart = 0;
    uint64_t uart_to_udp = 0;
    uint32_t last_status_ms = 0;

    while (true) {
        uint32_t ip = tailscale_link_ip();
        if (!tailscale_link_is_up() || ip == 0) {
            if (fd >= 0) {
                close(fd);
                fd = -1;
                bound_ip = 0;
                ESP_LOGW(TAG, "tailscale down, socket closed");
            }
            peer.valid = false;
            s_tx_len = 0;
            mavlink_active = false;
            status_led_set_gcs(false, false);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        if (fd >= 0 && ip != bound_ip) {
            close(fd);
            fd = -1;
        }
        if (fd < 0) {
            fd = open_socket(ip);
            if (fd < 0) {
                vTaskDelay(pdMS_TO_TICKS(5000));
                continue;
            }
            bound_ip = ip;
            ESP_LOGI(TAG, "listening on UDP port %d", UDP_PORT);
        }

        uint32_t now = pdTICKS_TO_MS(xTaskGetTickCount());

        /* Pixhawk -> peer */
        int n = uart_read_bytes(UDP_UART, s_uart_buf, sizeof(s_uart_buf), pdMS_TO_TICKS(1));
        if (n > 0) {
            mavlink_scan(&mav, s_uart_buf, n);
            uart_to_udp += n;

            if (mav.heartbeats != hb_seen) {
                hb_seen = mav.heartbeats;
                last_hb_ms = now;
                if (!mavlink_active) {
                    mavlink_active = true;
                    if (peer.valid) {
                        status_led_set_gcs(true, true);
                    }
                }
            }

            int off = 0;
            while (off < n) {
                size_t room = UDP_FLUSH_BYTES - s_tx_len;
                size_t take = (size_t)(n - off) < room ? (size_t)(n - off) : room;
                memcpy(s_tx + s_tx_len, s_uart_buf + off, take);
                s_tx_len += take;
                off += (int)take;
                if (s_tx_len == UDP_FLUSH_BYTES) {
                    flush_to_peer(fd, &peer, &sent, &dropped);
                }
            }
            s_last_uart_ms = now;
        }
        if (udp_should_flush(s_tx_len, now - s_last_uart_ms)) {
            flush_to_peer(fd, &peer, &sent, &dropped);
        }

        /* Peer -> Pixhawk */
        struct sockaddr_in src;
        socklen_t src_len = sizeof(src);
        int r = recvfrom(fd, s_rx, sizeof(s_rx), 0, (struct sockaddr *)&src, &src_len);
        if (r > 0) {
            if (udp_peer_accept(&peer, src.sin_addr.s_addr, src.sin_port)) {
                ESP_LOGI(TAG, "peer connected");
                status_led_set_gcs(true, mavlink_active);
            }
            last_rx_ms = now;
            if (uart_write_bytes(UDP_UART, (const char *)s_rx, r) == r) {
                peer_to_uart += r;
            }
        }

        if (peer.valid && udp_peer_expired(last_rx_ms, now)) {
            peer.valid = false;
            mavlink_active = false;
            ESP_LOGW(TAG, "peer silent for 15 s, dropped");
            status_led_set_gcs(false, false);
        }

        if (mavlink_active && status_led_heartbeat_stale(last_hb_ms, now)) {
            mavlink_active = false;
            if (peer.valid) {
                status_led_set_gcs(true, false);
            }
        }

        if (now - last_status_ms > STATUS_PERIOD_MS) {
            last_status_ms = now;
            ESP_LOGI(TAG, "status: peer %s, peer->uart %llu, uart->peer %llu, sent %llu, dropped %llu, frames %llu, heartbeats %llu",
                     peer.valid ? "yes" : "no",
                     (unsigned long long)peer_to_uart, (unsigned long long)uart_to_udp,
                     (unsigned long long)sent, (unsigned long long)dropped,
                     (unsigned long long)mav.frames, (unsigned long long)mav.heartbeats);
        }
    }
}

esp_err_t mavlink_udp_start(void)
{
    if (xTaskCreate(udp_task, "mavlink_udp", 6144, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "failed to create UDP task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

#endif /* APP_MAVLINK_TRANSPORT == APP_TRANSPORT_UDP */
