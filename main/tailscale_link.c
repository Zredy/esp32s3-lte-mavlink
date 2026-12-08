/*
 * Stage 2A: Tailscale over the ZTE MF831 CDC-ECM link.
 *
 * MicroLink is a Tailscale-protocol client for ESP-IDF (ts2021 control plane,
 * WireGuard data plane, DISCO/STUN, DERP). It rides on lwIP sockets, so the
 * ECM interface is just the underlay; no WiFi is required. The component's
 * WiFi-specific LAN endpoint advertisement is simply skipped when no WiFi STA
 * interface exists.
 *
 * USER CONFIG: the Tailscale auth key and device name are set in menuconfig
 * (MicroLink V2 -> Credentials). This file contains no credentials.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "microlink.h"
#include "status_led.h"
#include "tailscale_link.h"

static const char *TAG = "tailscale";

static microlink_t *s_ml;

static const char *state_name(microlink_state_t state)
{
    switch (state) {
    case ML_STATE_IDLE:
        return "IDLE";
    case ML_STATE_WIFI_WAIT:
        return "WIFI_WAIT";
    case ML_STATE_CONNECTING:
        return "CONNECTING";
    case ML_STATE_REGISTERING:
        return "REGISTERING";
    case ML_STATE_CONNECTED:
        return "CONNECTED";
    case ML_STATE_RECONNECTING:
        return "RECONNECTING";
    case ML_STATE_ERROR:
        return "ERROR";
    case ML_STATE_AUTH_FAILED:
        return "AUTH_FAILED";
    default:
        return "UNKNOWN";
    }
}

static void on_state_change(microlink_t *ml, microlink_state_t state, void *user_data)
{
    (void)user_data;

    switch (state) {
    case ML_STATE_CONNECTED:
        status_led_set(STATUS_LED_TS_UP);
        break;
    case ML_STATE_CONNECTING:
    case ML_STATE_REGISTERING:
    case ML_STATE_RECONNECTING:
        status_led_set(STATUS_LED_TS_CONNECTING);
        break;
    case ML_STATE_AUTH_FAILED:
    case ML_STATE_ERROR:
        status_led_set(STATUS_LED_ERROR);
        break;
    default:
        break;
    }

    if (state == ML_STATE_CONNECTED) {
        /* Connection is up: silence the periodic coordinator/STUN chatter. */
        esp_log_level_set("ml_coord", ESP_LOG_WARN);
        esp_log_level_set("ml_stun", ESP_LOG_WARN);

        char ip[16] = {0};
        microlink_ip_to_str(microlink_get_vpn_ip(ml), ip);
        ESP_LOGI(TAG, "state -> CONNECTED, VPN IP %s", ip);
        ESP_LOGI(TAG, "browse http://%s/ from any device on your tailnet", ip);
    } else {
        /* Keep connection progress visible while (re)connecting. */
        esp_log_level_set("ml_coord", ESP_LOG_INFO);
        esp_log_level_set("ml_stun", ESP_LOG_INFO);
        ESP_LOGI(TAG, "state -> %s", state_name(state));
    }
}

static void monitor_task(void *arg)
{
    (void)arg;

    bool was_up = false;

    while (true) {
        if (s_ml != NULL) {
            microlink_state_t state = microlink_get_state(s_ml);
            bool up = microlink_is_connected(s_ml);

            if (up && !was_up) {
                char ip[16] = {0};
                microlink_ip_to_str(microlink_get_vpn_ip(s_ml), ip);
                ESP_LOGI(TAG, "ONLINE at %s", ip);
            } else if (!up && was_up) {
                ESP_LOGW(TAG, "went offline (state %s)", state_name(state));
            }
            was_up = up;

            char ip[16] = {0};
            microlink_ip_to_str(microlink_get_vpn_ip(s_ml), ip);
            ESP_LOGI(TAG, "state=%s ip=%s heap=%u psram=%u",
                     state_name(state), ip,
                     (unsigned)esp_get_free_heap_size(),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        }

        vTaskDelay(pdMS_TO_TICKS(60000));
    }
}

esp_err_t tailscale_link_start(void)
{
    if (s_ml != NULL) {
        return ESP_OK;
    }

    if (CONFIG_ML_TAILSCALE_AUTH_KEY[0] == '\0' && !microlink_has_stored_credentials()) {
        ESP_LOGE(TAG, "No Tailscale auth key and no stored machine credentials.");
        ESP_LOGE(TAG, "Set MicroLink V2 -> Credentials -> Tailscale Auth Key "
                      "in menuconfig (sdkconfig), then rebuild.");
        return ESP_ERR_INVALID_STATE;
    }

    microlink_config_t config = {
        .auth_key = CONFIG_ML_TAILSCALE_AUTH_KEY,
        .device_name = CONFIG_ML_DEVICE_NAME,
        .enable_derp = true,
        .enable_stun = true,
        .enable_disco = true,
        .max_peers = (uint8_t)CONFIG_ML_MAX_PEERS,
    };

    ESP_LOGI(TAG, "initializing MicroLink as \"%s\"", CONFIG_ML_DEVICE_NAME);

    /*
     * MicroLink logs every WireGuard/UDP packet at INFO. That is far too noisy
     * for a telemetry bridge and wastes UART/CPU; keep only warnings from the
     * per-packet hot paths.
     */
    esp_log_level_set("ml_wg_mgr", ESP_LOG_WARN);
    esp_log_level_set("ml_net_io", ESP_LOG_WARN);
    esp_log_level_set("ml_derp", ESP_LOG_ERROR);

    s_ml = microlink_init(&config);
    if (s_ml == NULL) {
        ESP_LOGE(TAG, "microlink_init failed");
        return ESP_FAIL;
    }

    microlink_set_state_callback(s_ml, on_state_change, NULL);

    esp_err_t err = microlink_start(s_ml);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "microlink_start failed: %s", esp_err_to_name(err));
        return err;
    }

    if (xTaskCreate(monitor_task, "ts_mon", 4096, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "failed to create monitor task");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "started; waiting for control-plane registration");
    return ESP_OK;
}

bool tailscale_link_is_up(void)
{
    return s_ml != NULL && microlink_is_connected(s_ml);
}

uint32_t tailscale_link_ip(void)
{
    return s_ml != NULL ? microlink_get_vpn_ip(s_ml) : 0;
}
