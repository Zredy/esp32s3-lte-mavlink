/*
 * Onboard WS2812 status LED: state engine and renderer.
 *
 * Fail-open: if the LED is disabled or cannot be initialized, every call is a
 * no-op and the bridge, Tailscale and modem paths are unaffected.
 *
 * USER CONFIG: APP_STATUS_LED_* in main/app_config.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "status_led.h"
#include "app_config.h"

#if APP_STATUS_LED_ENABLE

#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "led_strip.h"
#include "led_strip_rmt.h"

static const char *TAG = "status_led";

#define RENDER_TICK_MS 20

typedef enum {
    PAT_SOLID,
    PAT_PULSE,
    PAT_SLOW_BLINK,
    PAT_FAST_BLINK,
} pattern_t;

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    pattern_t pattern;
} status_look_t;

static const status_look_t s_looks[] = {
    [STATUS_LED_BOOT]            = { 255, 255, 255, PAT_PULSE },
    [STATUS_LED_MODEM_WAIT]      = { 255, 180,   0, PAT_SLOW_BLINK },
    [STATUS_LED_NET_WAIT]        = { 255, 100,   0, PAT_PULSE },
    [STATUS_LED_TS_CONNECTING]   = { 160,   0, 255, PAT_PULSE },
    [STATUS_LED_TS_UP]           = {   0, 255,   0, PAT_SOLID },
    [STATUS_LED_GCS_CONNECTED]   = {   0,  80, 255, PAT_SLOW_BLINK },
    [STATUS_LED_MAVLINK_ACTIVE]  = {   0, 120, 255, PAT_SOLID },
    [STATUS_LED_ERROR]           = { 255,   0,   0, PAT_FAST_BLINK },
};

static led_strip_handle_t s_strip;
static TaskHandle_t s_task;
static portMUX_TYPE s_state_lock = portMUX_INITIALIZER_UNLOCKED;
static status_led_model_t s_model;
static uint8_t s_last_r, s_last_g, s_last_b;
static bool s_refresh_failed;

static uint32_t pattern_level(pattern_t pattern, uint32_t now_ms)
{
    switch (pattern) {
    case PAT_PULSE: {
        const uint32_t period = 1500;
        const uint32_t half = period / 2;
        uint32_t phase = now_ms % period;
        uint32_t up = phase < half ? phase : period - phase;
        return 30 + (255 - 30) * up / half;
    }
    case PAT_SLOW_BLINK:
        return (now_ms % 1000) < 500 ? 255 : 0;
    case PAT_FAST_BLINK:
        return (now_ms % 300) < 150 ? 255 : 0;
    case PAT_SOLID:
    default:
        return 255;
    }
}

static uint8_t scale_channel(uint8_t value, uint32_t level)
{
    return (uint8_t)((uint32_t)value * level * APP_STATUS_LED_BRIGHTNESS / (255 * 255));
}

static void render_task(void *arg)
{
    (void)arg;

    while (true) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(RENDER_TICK_MS));
        if (s_refresh_failed) {
            continue;
        }

        portENTER_CRITICAL(&s_state_lock);
        status_led_state_t state = status_led_model_resolve(&s_model);
        portEXIT_CRITICAL(&s_state_lock);

        const status_look_t *look = &s_looks[state];
        uint32_t level = pattern_level(look->pattern, (uint32_t)(esp_timer_get_time() / 1000));
        uint8_t r = scale_channel(look->r, level);
        uint8_t g = scale_channel(look->g, level);
        uint8_t b = scale_channel(look->b, level);

        if (r == s_last_r && g == s_last_g && b == s_last_b) {
            continue;
        }

        esp_err_t err = led_strip_set_pixel(s_strip, 0, r, g, b);
        if (err == ESP_OK) {
            err = led_strip_refresh(s_strip);
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "status LED refresh failed: %s; disabling updates", esp_err_to_name(err));
            s_refresh_failed = true;
            continue;
        }
        s_last_r = r;
        s_last_g = g;
        s_last_b = b;
    }
}

esp_err_t status_led_init(void)
{
    status_led_model_init(&s_model);

    led_strip_config_t strip_config = {
        .strip_gpio_num = APP_STATUS_LED_GPIO,
        .max_leds = 1,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .flags = {
            .invert_out = false,
        },
    };

    led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .mem_block_symbols = 64,
        .flags = {
            .with_dma = false,
        },
    };

    esp_err_t err = led_strip_new_rmt_device(&strip_config, &rmt_config, &s_strip);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "status LED init failed on GPIO%d: %s", APP_STATUS_LED_GPIO,
                 esp_err_to_name(err));
        return err;
    }

    if (xTaskCreate(render_task, "status_led", 2048, NULL, 3, &s_task) != pdPASS) {
        ESP_LOGW(TAG, "failed to create status LED task");
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "status LED on GPIO%d", APP_STATUS_LED_GPIO);
    return ESP_OK;
}

static void notify_render(void)
{
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}

void status_led_set(status_led_state_t state)
{
    portENTER_CRITICAL(&s_state_lock);
    status_led_model_set_link(&s_model, state);
    portEXIT_CRITICAL(&s_state_lock);
    notify_render();
}

void status_led_set_gcs(bool gcs, bool mavlink)
{
    portENTER_CRITICAL(&s_state_lock);
    status_led_model_set_gcs(&s_model, gcs, mavlink);
    portEXIT_CRITICAL(&s_state_lock);
    notify_render();
}

#else

esp_err_t status_led_init(void)
{
    return ESP_OK;
}

void status_led_set(status_led_state_t state)
{
    (void)state;
}

void status_led_set_gcs(bool gcs, bool mavlink)
{
    (void)gcs;
    (void)mavlink;
}

#endif /* APP_STATUS_LED_ENABLE */
