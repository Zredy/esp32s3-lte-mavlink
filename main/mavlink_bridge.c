/*
 * Stage 2C: transparent Pixhawk <-> Tailscale TCP bridge.
 *
 *   QGC --TCP 100.x.y.z:5760--> MicroLink/WireGuard --> lwIP socket
 *                                                        |
 *                                                        v
 *                                        UART1 <-> Pixhawk TELEM
 *
 * Wiring (3-wire, 57600 8N1):
 *   ESP GPIO17 (TX) -> Pixhawk TELEM RX
 *   ESP GPIO18 (RX) <- Pixhawk TELEM TX
 *   GND             <-> GND
 *   Do NOT connect the TELEM 5V pin.
 *
 * If you later need flow control (e.g. 921600), wire ESP RTS<->PX4 CTS and
 * ESP CTS<->PX4 RTS, then enable APP_MAVLINK_FLOW_CTRL in main/app_config.h.
 *
 * USER CONFIG: pins, baud and TCP port are in main/app_config.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/uart.h"
#include "esp_log.h"
#include "esp_netif.h"

#include "lwip/sockets.h"

#include "mavlink_bridge.h"
#include "status_led.h"
#include "tailscale_link.h"
#include "app_config.h"

/* USER CONFIG: see main/app_config.h */
#define MAVLINK_TCP_PORT    APP_MAVLINK_TCP_PORT
#define MAX_CLIENTS         1

#define MAVLINK_UART_PORT   APP_MAVLINK_UART
#define MAVLINK_UART_TX     APP_MAVLINK_TX_GPIO
#define MAVLINK_UART_RX     APP_MAVLINK_RX_GPIO
#define MAVLINK_UART_BAUD   APP_MAVLINK_BAUD
#define MAVLINK_UART_RX_BUF 4096
#define MAVLINK_UART_TX_BUF 4096

static const char *TAG = "mavlink_tcp";

static bool s_uart_ready;

typedef struct {
    uint8_t tail[300];
    int tail_len;
    uint64_t frames;
    uint64_t heartbeats;
} mavlink_stats_t;

/*
 * Lightweight MAVLink frame counter. It does not verify CRC; it walks the
 * frame length fields to distinguish a real MAVLink stream from console text
 * or a baud-mismatch garbage stream.
 */
static void mavlink_scan(mavlink_stats_t *st, const uint8_t *data, int len)
{
    /* Single bridge task at a time, so a static scratch buffer is safe and
     * keeps 2 KB off the task stack. */
    static uint8_t tmp[2048];
    if (len > (int)sizeof(tmp) - st->tail_len) {
        /* Should not happen with 1 KB reads; drop the stale tail. */
        st->tail_len = 0;
    }
    memcpy(tmp, st->tail, st->tail_len);
    memcpy(tmp + st->tail_len, data, len);
    int n = st->tail_len + len;

    int i = 0;
    while (i < n) {
        if (tmp[i] == 0xFD) {                 /* MAVLink 2 */
            if (i + 10 > n) break;
            int payload = tmp[i + 1];
            int total = payload + 12;
            if (i + total > n) break;
            uint32_t msgid = tmp[i + 7] | (tmp[i + 8] << 8) | ((uint32_t)tmp[i + 9] << 16);
            st->frames++;
            if (msgid == 0) {
                st->heartbeats++;
            }
            i += total;
        } else if (tmp[i] == 0xFE) {          /* MAVLink 1 */
            if (i + 6 > n) break;
            int payload = tmp[i + 1];
            int total = payload + 8;
            if (i + total > n) break;
            uint8_t msgid = tmp[i + 5];
            st->frames++;
            if (msgid == 0) {
                st->heartbeats++;
            }
            i += total;
        } else {
            i++;
        }
    }

    int rem = n - i;
    if (rem > (int)sizeof(st->tail)) {
        rem = sizeof(st->tail);
    }
    memcpy(st->tail, tmp + i, rem);
    st->tail_len = rem;
}

static void ip_str(uint32_t host_order_ip, char *buf, size_t len)
{
    /* esp_ip4addr_ntoa() expects network byte order. */
    esp_ip4_addr_t addr = { .addr = htonl(host_order_ip) };
    esp_ip4addr_ntoa(&addr, buf, (int)len);
}

static esp_err_t uart_bridge_init(void)
{
    if (s_uart_ready) {
        return ESP_OK;
    }

    const uart_config_t cfg = {
        .baud_rate = MAVLINK_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
#if APP_MAVLINK_FLOW_CTRL
        .flow_ctrl = UART_HW_FLOWCTRL_CTS_RTS,
        .rx_flow_ctrl_thresh = 122,
#else
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
#endif
        .source_clk = UART_SCLK_DEFAULT,
    };

    esp_err_t err = uart_param_config(MAVLINK_UART_PORT, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_param_config failed: %s", esp_err_to_name(err));
        return err;
    }

#if APP_MAVLINK_FLOW_CTRL
    err = uart_set_pin(MAVLINK_UART_PORT, MAVLINK_UART_TX, MAVLINK_UART_RX,
                       APP_MAVLINK_RTS_GPIO, APP_MAVLINK_CTS_GPIO);
#else
    err = uart_set_pin(MAVLINK_UART_PORT, MAVLINK_UART_TX, MAVLINK_UART_RX,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
#endif
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_set_pin failed: %s", esp_err_to_name(err));
        return err;
    }

    err = uart_driver_install(MAVLINK_UART_PORT, MAVLINK_UART_RX_BUF,
                              MAVLINK_UART_TX_BUF, 0, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_driver_install failed: %s", esp_err_to_name(err));
        return err;
    }

    s_uart_ready = true;
    ESP_LOGI(TAG, "UART%d ready: TX=GPIO%d RX=GPIO%d %d 8N1 (%s)",
             MAVLINK_UART_PORT, MAVLINK_UART_TX, MAVLINK_UART_RX, MAVLINK_UART_BAUD,
             APP_MAVLINK_FLOW_CTRL ? "RTS/CTS" : "3-wire");
    return ESP_OK;
}

static void serve_client(int fd, const struct sockaddr_in *peer)
{
    char peer_ip[16];
    esp_ip4addr_ntoa((const esp_ip4_addr_t *)&peer->sin_addr, peer_ip, sizeof(peer_ip));
    ESP_LOGI(TAG, "client connected from %s:%u", peer_ip, ntohs(peer->sin_port));
    status_led_set_gcs(true, false);

    /* Drop anything the Pixhawk sent while nobody was connected. */
    uart_flush_input(MAVLINK_UART_PORT);

    /* Never let a stalled QGC/LTE path block the bridge task. */
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));

    uint8_t buf[1024];
    uint64_t tcp_to_uart = 0;
    uint64_t uart_to_tcp = 0;
    TickType_t start_ticks = xTaskGetTickCount();
    bool warned_no_uart = false;
    bool logged_first = false;
    mavlink_stats_t mav = {0};
    bool mavlink_active = false;
    uint64_t hb_seen = 0;
    uint32_t last_hb_ms = 0;
    TickType_t last_status = xTaskGetTickCount();
    TickType_t last_client_rx = xTaskGetTickCount();

    while (true) {
        /* Pixhawk -> QGC */
        int n = uart_read_bytes(MAVLINK_UART_PORT, buf, sizeof(buf), pdMS_TO_TICKS(20));
        if (n > 0) {
            if (!logged_first) {
                logged_first = true;
                char hex[16 * 3 + 1];
                int m = n < 16 ? n : 16;
                int pos = 0;
                for (int i = 0; i < m; i++) {
                    pos += snprintf(hex + pos, sizeof(hex) - pos, "%02X ", buf[i]);
                }
                ESP_LOGI(TAG, "UART first %d bytes: %s", m, hex);
            }

            mavlink_scan(&mav, buf, n);
            uart_to_tcp += n;
            if (mav.heartbeats != hb_seen) {
                hb_seen = mav.heartbeats;
                last_hb_ms = pdTICKS_TO_MS(xTaskGetTickCount());
                if (!mavlink_active) {
                    mavlink_active = true;
                    status_led_set_gcs(true, true);
                }
            }

            int sent = 0;
            while (sent < n) {
                int w = send(fd, buf + sent, n - sent, 0);
                if (w > 0) {
                    sent += w;
                    continue;
                }
                if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    ESP_LOGW(TAG, "TCP send backpressure, dropping %d of %d bytes",
                             n - sent, n);
                    break;
                }
                ESP_LOGW(TAG, "TCP send failed, errno %d", errno);
                goto done;
            }
        } else if (!warned_no_uart && uart_to_tcp == 0 &&
                   (xTaskGetTickCount() - start_ticks) > pdMS_TO_TICKS(5000)) {
            ESP_LOGW(TAG, "no UART RX after 5 s: check Pixhawk TX pin, baud, "
                          "TELEM port mode/flow control");
            warned_no_uart = true;
        }

        /* QGC -> Pixhawk */
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        struct timeval tv = { .tv_sec = 0, .tv_usec = 0 };

        int sel = select(fd + 1, &rfds, NULL, NULL, &tv);
        if (sel > 0) {
            int r = recv(fd, buf, sizeof(buf), 0);
            if (r == 0) {
                break;
            }
            if (r < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    continue;
                }
                ESP_LOGW(TAG, "TCP recv failed, errno %d", errno);
                break;
            }
            last_client_rx = xTaskGetTickCount();
            int written = uart_write_bytes(MAVLINK_UART_PORT, (const char *)buf, r);
            if (written < 0) {
                ESP_LOGW(TAG, "UART write failed");
                break;
            }
            if (written != r) {
                ESP_LOGW(TAG, "UART short write %d/%d", written, r);
            }
            tcp_to_uart += r;
        } else if (sel < 0 && errno != EINTR) {
            ESP_LOGW(TAG, "select failed, errno %d", errno);
            break;
        }

        if (mavlink_active && status_led_heartbeat_stale(last_hb_ms, pdTICKS_TO_MS(xTaskGetTickCount()))) {
            mavlink_active = false;
            status_led_set_gcs(true, false);
        }

        /* QGC sends a heartbeat every second; silence means the link is dead. */
        if ((xTaskGetTickCount() - last_client_rx) > pdMS_TO_TICKS(15000)) {
            ESP_LOGW(TAG, "no QGC data for 15 s, closing client");
            break;
        }

        if (!tailscale_link_is_up()) {
            ESP_LOGW(TAG, "tailscale went down, closing client");
            break;
        }

        if ((xTaskGetTickCount() - last_status) > pdMS_TO_TICKS(10000)) {
            last_status = xTaskGetTickCount();
            ESP_LOGI(TAG, "status: tcp->uart %llu, uart->tcp %llu, frames %llu, heartbeats %llu",
                     (unsigned long long)tcp_to_uart, (unsigned long long)uart_to_tcp,
                     (unsigned long long)mav.frames, (unsigned long long)mav.heartbeats);
        }
    }

done:
    close(fd);
    ESP_LOGI(TAG, "client disconnected (tcp->uart %llu, uart->tcp %llu, "
                  "mavlink frames %llu, heartbeats %llu)",
             (unsigned long long)tcp_to_uart, (unsigned long long)uart_to_tcp,
             (unsigned long long)mav.frames, (unsigned long long)mav.heartbeats);
    status_led_set_gcs(false, false);
}

static int open_listener(uint32_t vpn_ip)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        ESP_LOGE(TAG, "socket failed, errno %d", errno);
        return -1;
    }

    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(MAVLINK_TCP_PORT),
        /* microlink_get_vpn_ip() is host order; sockaddr wants network order */
        .sin_addr.s_addr = htonl(vpn_ip),
    };

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "bind to VPN IP failed, errno %d", errno);
        close(fd);
        return -1;
    }
    if (listen(fd, MAX_CLIENTS) != 0) {
        ESP_LOGE(TAG, "listen failed, errno %d", errno);
        close(fd);
        return -1;
    }

    return fd;
}

static void bridge_task(void *arg)
{
    (void)arg;

    int listen_fd = -1;
    uint32_t bound_ip = 0;

    while (true) {
        if (!tailscale_link_is_up()) {
            if (listen_fd >= 0) {
                close(listen_fd);
                listen_fd = -1;
                bound_ip = 0;
                ESP_LOGW(TAG, "tailscale down, listener closed");
            }
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        uint32_t ip = tailscale_link_ip();
        if (ip == 0) {
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        if (listen_fd >= 0 && ip != bound_ip) {
            close(listen_fd);
            listen_fd = -1;
            bound_ip = 0;
        }

        if (listen_fd < 0) {
            listen_fd = open_listener(ip);
            if (listen_fd < 0) {
                vTaskDelay(pdMS_TO_TICKS(5000));
                continue;
            }
            bound_ip = ip;
            char ipbuf[16];
            ip_str(ip, ipbuf, sizeof(ipbuf));
            ESP_LOGI(TAG, "listening on %s:%d", ipbuf, MAVLINK_TCP_PORT);
        }

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(listen_fd, &rfds);
        struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };

        int sel = select(listen_fd + 1, &rfds, NULL, NULL, &tv);
        if (sel <= 0) {
            continue;
        }

        struct sockaddr_in peer;
        socklen_t peer_len = sizeof(peer);
        int client = accept(listen_fd, (struct sockaddr *)&peer, &peer_len);
        if (client < 0) {
            ESP_LOGW(TAG, "accept failed, errno %d", errno);
            continue;
        }

        serve_client(client, &peer);
    }
}

esp_err_t mavlink_bridge_start(void)
{
    esp_err_t err = uart_bridge_init();
    if (err != ESP_OK) {
        return err;
    }

    if (xTaskCreate(bridge_task, "mavlink_tcp", 8192, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "failed to create bridge task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
