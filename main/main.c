/*
 * ESP32-S3 + ZTE MF831 (CDC-ECM) bench test
 * ---------------------------------------
 * Stage 1 of the LTE telemetry link. This firmware deliberately does NOT
 * include Tailscale, MAVLink or the Pixhawk UART yet. It only proves that:
 *
 *   1. the stick enumerates on the ESP32-S3 USB host,
 *   2. it switches itself from 19d2:1225 (CD-ROM) to 19d2:1405 (CDC-ECM),
 *   3. the ECM driver binds and DHCP gives us an address,
 *   4. DNS, TCP and HTTP actually work through the carrier.
 *
 * If this passes, the rest (TCP server on 5760, MicroLink, Pixhawk bridge)
 * is application code on top of a working netif.
 *
 * USER CONFIG: hardware pins / baud / TCP port are in main/app_config.h.
 * Tailscale credentials are in menuconfig (MicroLink V2 -> Credentials),
 * never in this file.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_system.h"
#include "nvs_flash.h"

#include "lwip/netdb.h"
#include "lwip/sockets.h"

#include "iot_eth.h"
#include "iot_eth_netif_glue.h"
#include "iot_usbh_cdc.h"
#include "iot_usbh_ecm.h"

#include "app_config.h"
#include "mavlink_bridge.h"
#include "modem_modeswitch.h"
#include "status_led.h"
#include "tailscale_link.h"

/* USER CONFIG: see main/app_config.h */
#define MODEM_VID APP_MODEM_VID
#define MODEM_PID APP_MODEM_PID

#define GOT_IP_BIT BIT0

/* Diagnostics from stage 1; off now that the link is proven. */
#define ENABLE_NET_TESTS APP_ENABLE_NET_TESTS

static const char *TAG = "lte_bench";

static EventGroupHandle_t s_events;
static iot_eth_driver_t *s_eth_driver;
static esp_netif_t *s_netif;

/* ------------------------------------------------------------------------- */
/* Events                                                                     */
/* ------------------------------------------------------------------------- */

static void on_iot_eth_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)data;

    switch (id) {
    case IOT_ETH_EVENT_START:
        ESP_LOGI(TAG, "ECM driver started, waiting for device");
        status_led_set(STATUS_LED_MODEM_WAIT);
        break;
    case IOT_ETH_EVENT_CONNECTED:
        ESP_LOGI(TAG, "ECM device attached, link up");
        status_led_set(STATUS_LED_NET_WAIT);
        break;
    case IOT_ETH_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "ECM device detached, link down");
        xEventGroupClearBits(s_events, GOT_IP_BIT);
        status_led_set(STATUS_LED_MODEM_WAIT);
        break;
    case IOT_ETH_EVENT_STOP:
        ESP_LOGW(TAG, "ECM driver stopped");
        break;
    default:
        break;
    }
}

static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;

    if (id == IP_EVENT_ETH_GOT_IP) {
        const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "Got DHCP lease: ip " IPSTR ", mask " IPSTR ", gw " IPSTR,
                 IP2STR(&ev->ip_info.ip),
                 IP2STR(&ev->ip_info.netmask),
                 IP2STR(&ev->ip_info.gw));
        xEventGroupSetBits(s_events, GOT_IP_BIT);
        if (tailscale_link_is_up()) {
            status_led_set(STATUS_LED_TS_UP);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Bring-up                                                                   */
/* ------------------------------------------------------------------------- */

static esp_err_t start_modem_netif(void)
{
    /* The driver takes ownership of this list (see Espressif's example). */
    usb_device_match_id_t *ids = calloc(2, sizeof(usb_device_match_id_t));
    if (ids == NULL) {
        ESP_LOGE(TAG, "Out of memory for the USB match list");
        return ESP_ERR_NO_MEM;
    }
    ids[0].match_flags = USB_DEVICE_ID_MATCH_VID_PID;
    ids[0].idVendor = MODEM_VID;
    ids[0].idProduct = MODEM_PID;
    /* ids[1] is already zeroed by calloc: end-of-list marker. */

    iot_usbh_ecm_config_t ecm_cfg = {
        .match_id_list = ids,
    };

    ESP_LOGI(TAG, "Registering ECM driver for %04x:%04x", MODEM_VID, MODEM_PID);
    esp_err_t err = iot_eth_new_usb_ecm(&ecm_cfg, &s_eth_driver);
    if (err != ESP_OK || s_eth_driver == NULL) {
        ESP_LOGE(TAG, "iot_eth_new_usb_ecm failed: %s", esp_err_to_name(err));
        return err != ESP_OK ? err : ESP_FAIL;
    }

    iot_eth_handle_t eth_handle = NULL;
    iot_eth_config_t eth_cfg = {
        .driver = s_eth_driver,
        .stack_input = NULL,
    };
    err = iot_eth_install(&eth_cfg, &eth_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "iot_eth_install failed: %s", esp_err_to_name(err));
        return err;
    }

    esp_netif_inherent_config_t inherent = ESP_NETIF_INHERENT_DEFAULT_ETH();
    inherent.if_key = "LTE_ECM";
    inherent.if_desc = "ZTE MF831 (CDC-ECM)";

    esp_netif_config_t netif_cfg = {
        .base = &inherent,
        .driver = NULL,
        .stack = ESP_NETIF_NETSTACK_DEFAULT_ETH,
    };
    s_netif = esp_netif_new(&netif_cfg);
    if (s_netif == NULL) {
        ESP_LOGE(TAG, "esp_netif_new failed");
        return ESP_FAIL;
    }

    iot_eth_netif_glue_handle_t glue = iot_eth_new_netif_glue(eth_handle);
    if (glue == NULL) {
        ESP_LOGE(TAG, "iot_eth_new_netif_glue failed");
        return ESP_FAIL;
    }
    esp_netif_attach(s_netif, glue);

    err = iot_eth_start(eth_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "iot_eth_start failed: %s", esp_err_to_name(err));
        return err;
    }

    /* Make sure sockets and DNS use this interface. */
    esp_netif_set_default_netif(s_netif);
    return ESP_OK;
}

static void log_netif_info(void)
{
    esp_netif_ip_info_t ip = {0};
    if (esp_netif_get_ip_info(s_netif, &ip) == ESP_OK) {
        ESP_LOGI(TAG, "Interface %s: ip " IPSTR ", mask " IPSTR ", gw " IPSTR,
                 esp_netif_get_ifkey(s_netif),
                 IP2STR(&ip.ip), IP2STR(&ip.netmask), IP2STR(&ip.gw));
    }

    esp_netif_dns_info_t dns = {0};
    if (esp_netif_get_dns_info(s_netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK &&
            dns.ip.type == ESP_IPADDR_TYPE_V4) {
        ESP_LOGI(TAG, "DNS server: " IPSTR, IP2STR(&dns.ip.u_addr.ip4));
    } else {
        ESP_LOGW(TAG, "No DNS server learned via DHCP");
    }

    ESP_LOGI(TAG, "Free heap: %u bytes (min %u), PSRAM free: %u",
             (unsigned)esp_get_free_heap_size(),
             (unsigned)esp_get_minimum_free_heap_size(),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

#if ENABLE_NET_TESTS
/* ------------------------------------------------------------------------- */
/* Network probes                                                             */
/* ------------------------------------------------------------------------- */

/*
 * Resolve host and open a TCP connection, with a timeout.
 * Returns a non-blocking socket on success, -1 on failure.
 */
static int connect_tcp(const char *host, uint16_t port, int timeout_ms)
{
    char portstr[6];
    snprintf(portstr, sizeof(portstr), "%u", (unsigned)port);

    struct addrinfo hints = {
        .ai_family = AF_INET,
        .ai_socktype = SOCK_STREAM,
    };
    struct addrinfo *res = NULL;

    int gai = getaddrinfo(host, portstr, &hints, &res);
    if (gai != 0 || res == NULL) {
        ESP_LOGE(TAG, "DNS: %s -> failed (%d)", host, gai);
        return -1;
    }

    char ipbuf[16];
    const struct sockaddr_in *sin = (const struct sockaddr_in *)res->ai_addr;
    ESP_LOGI(TAG, "DNS: %s -> %s", host,
             esp_ip4addr_ntoa((const esp_ip4_addr_t *)&sin->sin_addr,
                              ipbuf, sizeof(ipbuf)));

    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0) {
        ESP_LOGE(TAG, "socket() failed, errno %d", errno);
        freeaddrinfo(res);
        return -1;
    }

    int flags = fcntl(sock, F_GETFL, 0);
    fcntl(sock, F_SETFL, flags | O_NONBLOCK);

    bool connected = false;
    int rc = connect(sock, res->ai_addr, res->ai_addrlen);
    if (rc == 0) {
        connected = true;
    } else if (errno == EINPROGRESS) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(sock, &wfds);

        struct timeval tv = {
            .tv_sec = timeout_ms / 1000,
            .tv_usec = (timeout_ms % 1000) * 1000,
        };
        if (select(sock + 1, NULL, &wfds, NULL, &tv) > 0) {
            int so_error = 0;
            socklen_t len = sizeof(so_error);
            getsockopt(sock, SOL_SOCKET, SO_ERROR, &so_error, &len);
            connected = (so_error == 0);
            if (!connected) {
                errno = so_error;
            }
        }
    }

    if (!connected) {
        ESP_LOGE(TAG, "TCP: %s:%u connect failed (errno %d)", host, port, errno);
        close(sock);
        freeaddrinfo(res);
        return -1;
    }

    /* Socket stays non-blocking; callers use select() for timeouts. */
    freeaddrinfo(res);
    return sock;
}

/* Wait until a non-blocking socket is readable/writable, or timeout. */
static bool wait_fd(int sock, bool for_write, int timeout_ms)
{
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(sock, &fds);

    struct timeval tv = {
        .tv_sec = timeout_ms / 1000,
        .tv_usec = (timeout_ms % 1000) * 1000,
    };
    return select(sock + 1, for_write ? NULL : &fds,
                  for_write ? &fds : NULL, NULL, &tv) > 0;
}

static bool tcp_probe(const char *host, uint16_t port)
{
    int sock = connect_tcp(host, port, 8000);
    if (sock < 0) {
        return false;
    }
    ESP_LOGI(TAG, "TCP: %s:%u -> OK", host, port);
    close(sock);
    return true;
}

/*
 * Full HTTP/1.0 GET. This proves DNS + routing + payload in both directions.
 * api.ipify.org returns the carrier-assigned public IP in the body, which is
 * also useful to see whether the SIM is behind CGNAT.
 */
static bool http_get(const char *host, const char *path)
{
    int sock = connect_tcp(host, 80, 8000);
    if (sock < 0) {
        return false;
    }

    char request[192];
    int len = snprintf(request, sizeof(request),
                       "GET %s HTTP/1.0\r\n"
                       "Host: %s\r\n"
                       "User-Agent: esp-lte-bench\r\n"
                       "Connection: close\r\n\r\n",
                       path, host);
    int sent = 0;
    while (sent < len) {
        int n = send(sock, request + sent, len - sent, 0);
        if (n > 0) {
            sent += n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) &&
                wait_fd(sock, true, 8000)) {
            continue;
        }
        ESP_LOGE(TAG, "HTTP: send failed (errno %d)", errno);
        close(sock);
        return false;
    }

    char response[257];
    int total = 0;
    while (total < (int)sizeof(response) - 1) {
        if (!wait_fd(sock, false, 8000)) {
            break; /* timeout */
        }
        int r = recv(sock, response + total, sizeof(response) - 1 - total, 0);
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            continue;
        }
        if (r <= 0) {
            break; /* peer closed or error */
        }
        total += r;
    }
    response[total] = '\0';
    close(sock);

    if (total == 0) {
        ESP_LOGE(TAG, "HTTP: no response from %s", host);
        return false;
    }

    /* Make the log single-line. */
    for (int i = 0; i < total; i++) {
        if (response[i] == '\r' || response[i] == '\n') {
            response[i] = ' ';
        }
    }
    ESP_LOGI(TAG, "HTTP: %s%s -> %d bytes: %.140s", host, path, total, response);
    return true;
}

static void net_test_task(void *arg)
{
    (void)arg;

    vTaskDelay(pdMS_TO_TICKS(3000)); /* let DNS settle after DHCP */

    while (true) {
        /* Pause while the link is down (e.g. stick re-enumerating). */
        xEventGroupWaitBits(s_events, GOT_IP_BIT, pdFALSE, pdTRUE, portMAX_DELAY);

        ESP_LOGI(TAG, "===== network checks =====");
        tcp_probe("1.1.1.1", 443);          /* routing, no DNS needed */
        tcp_probe("8.8.8.8", 53);           /* second route check */
        http_get("api.ipify.org", "/");     /* DNS + HTTP + public IP */

        log_netif_info();
        vTaskDelay(pdMS_TO_TICKS(20000));
    }
}
#endif /* ENABLE_NET_TESTS */

static const char *dhcp_state_name(esp_netif_dhcp_status_t state)
{
    switch (state) {
    case ESP_NETIF_DHCP_INIT:
        return "INIT";
    case ESP_NETIF_DHCP_STARTED:
        return "STARTED";
    case ESP_NETIF_DHCP_STOPPED:
        return "STOPPED";
    default:
        return "UNKNOWN";
    }
}

/*
 * Tailscale needs TLS (control plane) and sane timestamps (WireGuard
 * handshakes). Do not start MicroLink before the clock is set.
 */
static void on_time_synced(struct timeval *tv)
{
    ESP_LOGI(TAG, "SNTP sync event: epoch %lld", (long long)tv->tv_sec);
}

static void sync_time(void)
{
    /*
     * Use an IPv4 literal. lwIP is dual-stack because MicroLink needs the
     * ip_addr_t union, and the ECM interface only has a link-local IPv6
     * address. A hostname can resolve to AAAA and leave SNTP waiting on an
     * unusable IPv6 path. 162.159.200.123 is time.cloudflare.com.
     */
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("162.159.200.123");
    esp_sntp_set_time_sync_notification_cb(on_time_synced);

    esp_err_t err = esp_netif_sntp_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SNTP init failed: %s", esp_err_to_name(err));
        return;
    }

    err = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(30000));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SNTP sync wait failed: %s (background SNTP may still sync)",
                 esp_err_to_name(err));
        return;
    }

    time_t now = time(NULL);
    struct tm tm_utc;
    gmtime_r(&now, &tm_utc);
    ESP_LOGI(TAG, "time synced: %04d-%02d-%02d %02d:%02d:%02d UTC",
             tm_utc.tm_year + 1900, tm_utc.tm_mon + 1, tm_utc.tm_mday,
             tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec);
}

/*
 * Fallback if the stick's DHCP server does not answer. The MF831's ECM
 * interface is always 192.168.0.1/24; a static address keeps the link usable
 * (and lets us tell "DHCP broken" from "LTE/data broken").
 */
static void apply_static_fallback(void)
{
    ESP_LOGW(TAG, "DHCP timed out; using static 192.168.0.2/24 gw 192.168.0.1");

    esp_netif_dhcpc_stop(s_netif); /* ignore ALREADY_STOPPED */

    esp_netif_ip_info_t ip = {0};
    IP4_ADDR(&ip.ip, 192, 168, 0, 2);
    IP4_ADDR(&ip.netmask, 255, 255, 255, 0);
    IP4_ADDR(&ip.gw, 192, 168, 0, 1);

    esp_err_t err = esp_netif_set_ip_info(s_netif, &ip);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "static IP failed: %s", esp_err_to_name(err));
        status_led_set(STATUS_LED_ERROR);
        return;
    }

    esp_netif_dns_info_t dns = {0};
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    IP4_ADDR(&dns.ip.u_addr.ip4, 192, 168, 0, 1);
    esp_netif_set_dns_info(s_netif, ESP_NETIF_DNS_MAIN, &dns);

    xEventGroupSetBits(s_events, GOT_IP_BIT);
    log_netif_info();
}

/* ------------------------------------------------------------------------- */
/* app_main                                                                   */
/* ------------------------------------------------------------------------- */

void app_main(void)
{
    (void)status_led_init(); /* optional, fail-open */

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    s_events = xEventGroupCreate();
    configASSERT(s_events != NULL);

    esp_event_handler_instance_t eth_instance;
    esp_event_handler_instance_t ip_instance;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
                        IOT_ETH_EVENT, ESP_EVENT_ANY_ID, on_iot_eth_event, NULL, &eth_instance));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
                        IP_EVENT, IP_EVENT_ETH_GOT_IP, on_got_ip, NULL, &ip_instance));

    /*
     * This installs the USB host driver (skip_init_usb_host_driver = false)
     * and the CDC host class used by the ECM driver.
     */
    usbh_cdc_driver_config_t usb_cfg = {
        .task_stack_size = 4096,
        .task_priority = configMAX_PRIORITIES - 1,
        .task_coreid = 0,
        .skip_init_usb_host_driver = false,
    };
    ESP_ERROR_CHECK(usbh_cdc_driver_install(&usb_cfg));

    /*
     * The stick boots as 19d2:1225 (CD-ROM). It only switches to ECM when
     * the host sends the SCSI "eject" that usb_modeswitch normally sends.
     * This client does that in firmware, before the ECM driver can bind.
     */
    status_led_set(STATUS_LED_MODEM_WAIT);
    ESP_ERROR_CHECK(modem_modeswitch_start());

    ESP_ERROR_CHECK(start_modem_netif());

    ESP_LOGI(TAG, "Waiting for the modem. Expect 19d2:1225 (CD-ROM), then an "
                  "eject, then 19d2:1405 (CDC-ECM) and DHCP.");

    bool first_wait = true;
    bool static_tried = false;
    int waited_ms = 0;

    while (true) {
        EventBits_t bits = xEventGroupWaitBits(s_events, GOT_IP_BIT, pdFALSE, pdTRUE,
                                               pdMS_TO_TICKS(15000));
        if (bits & GOT_IP_BIT) {
            break;
        }
        waited_ms += 15000;

        if (first_wait) {
            ESP_LOGW(TAG, "No DHCP lease yet. Still waiting for 19d2:1405 ...");
            first_wait = false;
        } else {
            ESP_LOGW(TAG, "Still no DHCP lease. Check the USB log above for "
                  "'EP MPS' errors or a device that never switched modes.");
        }

        esp_netif_dhcp_status_t dhcp = ESP_NETIF_DHCP_INIT;
        if (esp_netif_dhcpc_get_status(s_netif, &dhcp) == ESP_OK) {
            ESP_LOGW(TAG, "DHCP client state: %s", dhcp_state_name(dhcp));
        } else {
            ESP_LOGW(TAG, "DHCP client status unavailable");
        }

        if (!static_tried && waited_ms >= 45000) {
            static_tried = true;
            apply_static_fallback();
        }
    }

    esp_netif_set_default_netif(s_netif);
    log_netif_info();

    sync_time();

    /*
     * Stage 2A: bring up Tailscale over the ECM underlay. Do this only after
     * DHCP and time sync, because MicroLink's control-plane/DERP sockets need
     * a working default route and valid certificates.
     */
    status_led_set(STATUS_LED_TS_CONNECTING);
    ESP_ERROR_CHECK(tailscale_link_start());

    /* Stage 2B: inbound TCP 5760 on the VPN IP (echo for now). */
    ESP_ERROR_CHECK(mavlink_bridge_start());

#if ENABLE_NET_TESTS
    xTaskCreate(net_test_task, "net_test", 4096, NULL, 5, NULL);
#endif
}
