/*
 * Onboard WS2812 status LED: driver and state storage.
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

#include "esp_log.h"
#include "led_strip.h"
#include "led_strip_rmt.h"

static const char *TAG = "status_led";

static led_strip_handle_t s_strip;
static status_led_state_t s_state = STATUS_LED_BOOT;

static uint32_t scale_channel(uint32_t value)
{
    return value * APP_STATUS_LED_BRIGHTNESS / 255;
}

esp_err_t status_led_init(void)
{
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

    led_strip_set_pixel(s_strip, 0, scale_channel(255), scale_channel(255), scale_channel(255));
    led_strip_refresh(s_strip);
    ESP_LOGI(TAG, "status LED on GPIO%d", APP_STATUS_LED_GPIO);
    return ESP_OK;
}

void status_led_set(status_led_state_t state)
{
    s_state = state;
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

#endif /* APP_STATUS_LED_ENABLE */
