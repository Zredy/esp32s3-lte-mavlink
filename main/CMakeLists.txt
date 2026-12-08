idf_component_register(
    SRCS "main.c" "modem_modeswitch.c" "tailscale_link.c" "mavlink_bridge.c" "mavlink_stats.c" "mavlink_udp.c" "mavlink_udp_logic.c" "status_led.c" "status_led_logic.c"
    INCLUDE_DIRS "."
    REQUIRES
        esp_netif
        esp_event
        esp_driver_uart
        nvs_flash
        lwip
        usb
        iot_eth
        iot_usbh_cdc
        iot_usbh_ecm
        microlink
        led_strip
)
