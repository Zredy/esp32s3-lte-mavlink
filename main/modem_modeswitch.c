/*
 * ZTE ZeroCD mode switch from ESP32-S3
 * ------------------------------------
 * The MF831 comes up as 19d2:1225 (CD-ROM + card reader). It only becomes
 * 19d2:1405 (CDC-ECM) when the host sends the "eject" SCSI command that
 * usb_modeswitch normally sends. ESP-IDF has no usb_modeswitch agent, so this
 * client does it in firmware.
 *
 * Reference: usb_modeswitch's StandardEject path, which sends two 31-byte
 * Bulk-Only CBWs to the mass-storage interface:
 *
 *   1) "Allow medium removal"  START STOP UNIT (0x1E), LoEj=0
 *   2) "Eject"                 START STOP UNIT (0x1B), LoEj=1
 *
 * Both are sent to the bulk OUT endpoint of the first MSC interface, followed
 * by an optional 13-byte CSW read. The device then disconnects and re-enumerates
 * as 19d2:1405 (CDC-ECM).
 *
 * USER CONFIG: modem VID/PIDs are in main/app_config.h.
 * This file only acts on ZTE_CDROM_PID (1225) and ignores 1405.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_log.h"

#include "usb/usb_host.h"
#include "usb/usb_types_ch9.h"

#include "app_config.h"
#include "modem_modeswitch.h"

static const char *TAG = "zero_cd";

/* USER CONFIG: see main/app_config.h */
#define ZTE_VID        APP_MODEM_VID
#define ZTE_CDROM_PID  APP_MODEM_CDROM_PID

#define CBW_LEN 31
#define CSW_LEN 13

/* usb_modeswitch StandardEject: message 1, "allow medium removal" (0x1E). */
static const uint8_t s_eject_prepare[CBW_LEN] = {
    0x55, 0x53, 0x42, 0x43, 0x12, 0x34, 0x56, 0x78,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06,
    0x1e, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

/* usb_modeswitch StandardEject: message 2, "eject" (0x1B, LoEj=1). */
static const uint8_t s_eject_go[CBW_LEN] = {
    0x55, 0x53, 0x42, 0x43, 0x12, 0x34, 0x56, 0x79,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06,
    0x1b, 0x00, 0x00, 0x00, 0x02, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static usb_host_client_handle_t s_client;
static QueueHandle_t s_dev_queue;

/* ------------------------------------------------------------------------- */
/* USB plumbing                                                               */
/* ------------------------------------------------------------------------- */

static void transfer_done_cb(usb_transfer_t *transfer)
{
    SemaphoreHandle_t done = (SemaphoreHandle_t)transfer->context;
    if (done) {
        xSemaphoreGive(done);
    }
    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED &&
            transfer->status != USB_TRANSFER_STATUS_NO_DEVICE) {
        ESP_LOGW(TAG, "transfer status %d", transfer->status);
    }
}

static esp_err_t bulk_transfer(usb_device_handle_t dev, uint8_t ep, uint16_t mps,
                               const void *out_data, size_t out_len,
                               void *in_data, size_t in_len, int timeout_ms)
{
    /*
     * For bulk IN the transfer length must be an integer multiple of the
     * endpoint MPS; the device terminates it with a short packet (CSW is 13
     * bytes on a 64-byte MPS endpoint).
     */
    size_t len = out_data ? out_len : in_len;
    if (in_data) {
        if (mps == 0) {
            mps = 64; /* invalid descriptor; assume FS bulk MPS */
        }
        len = ((in_len + mps - 1) / mps) * mps;
    }

    usb_transfer_t *xfer = NULL;
    esp_err_t err = usb_host_transfer_alloc(len, 0, &xfer);
    if (err != ESP_OK) {
        return err;
    }

    /*
     * One semaphore per transfer. If a transfer times out we leak its
     * semaphore and buffer, but a late callback can never wake up a newer
     * transfer on the same endpoint.
     */
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    if (done == NULL) {
        usb_host_transfer_free(xfer);
        return ESP_ERR_NO_MEM;
    }

    xfer->device_handle = dev;
    xfer->bEndpointAddress = ep;
    xfer->callback = transfer_done_cb;
    xfer->context = done;
    xfer->timeout_ms = timeout_ms;
    xfer->num_bytes = len;

    if (out_data) {
        memcpy(xfer->data_buffer, out_data, out_len);
    }

    err = usb_host_transfer_submit(xfer);
    if (err == ESP_OK) {
        if (xSemaphoreTake(done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
            ESP_LOGW(TAG, "bulk transfer timeout on EP 0x%02x", ep);
            return ESP_ERR_TIMEOUT; /* leak transfer + semaphore on purpose */
        }
        if (in_data && xfer->status == USB_TRANSFER_STATUS_COMPLETED) {
            size_t copy = xfer->actual_num_bytes < in_len ? xfer->actual_num_bytes : in_len;
            memcpy(in_data, xfer->data_buffer, copy);
        }
        err = (xfer->status == USB_TRANSFER_STATUS_COMPLETED) ? ESP_OK : ESP_FAIL;
        usb_host_transfer_free(xfer);
    } else {
        usb_host_transfer_free(xfer);
    }

    vSemaphoreDelete(done);
    return err;
}

/*
 * Walk the raw configuration descriptor and return the first mass-storage
 * interface that has both bulk endpoints.
 */
static bool find_msc_interface(const usb_config_desc_t *cfg, uint8_t *itf_num,
                               uint8_t *bulk_out, uint8_t *bulk_in,
                               uint16_t *mps_out)
{
    const uint8_t *p = (const uint8_t *)cfg;
    const uint8_t *end = p + cfg->wTotalLength;

    int cur_itf = -1;
    bool cur_is_msc = false;
    uint8_t out = 0;
    uint8_t in = 0;
    uint16_t mps = 0;

    while (p + 2 <= end) {
        uint8_t len = p[0];
        uint8_t type = p[1];
        if (len < 2) {
            break;
        }

        if (type == USB_B_DESCRIPTOR_TYPE_INTERFACE && len >= USB_INTF_DESC_SIZE) {
            const usb_intf_desc_t *itf = (const usb_intf_desc_t *)p;
            /* If the previous MSC interface was complete, stop there. */
            if (cur_is_msc && out && in) {
                break;
            }
            cur_itf = itf->bInterfaceNumber;
            cur_is_msc = (itf->bInterfaceClass == USB_CLASS_MASS_STORAGE);
            out = 0;
            in = 0;
            mps = 0;
        } else if (type == USB_B_DESCRIPTOR_TYPE_ENDPOINT && len >= USB_EP_DESC_SIZE && cur_is_msc) {
            const usb_ep_desc_t *ep = (const usb_ep_desc_t *)p;
            if (USB_EP_DESC_GET_XFERTYPE(ep) == USB_BM_ATTRIBUTES_XFER_BULK) {
                if (USB_EP_DESC_GET_EP_DIR(ep)) {
                    in = ep->bEndpointAddress;
                    mps = USB_EP_DESC_GET_MPS(ep);
                } else {
                    out = ep->bEndpointAddress;
                }
            }
        }
        p += len;
    }

    if (cur_is_msc && out && in) {
        *itf_num = (uint8_t)cur_itf;
        *bulk_out = out;
        *bulk_in = in;
        *mps_out = mps;
        return true;
    }
    return false;
}

static bool eject_once(uint8_t dev_addr)
{
    usb_device_handle_t dev = NULL;
    esp_err_t err = usb_host_device_open(s_client, dev_addr, &dev);
    if (err != ESP_OK) {
        return false; /* device already gone */
    }

    const usb_device_desc_t *desc = NULL;
    if (usb_host_get_device_descriptor(dev, &desc) != ESP_OK || desc == NULL) {
        usb_host_device_close(s_client, dev);
        return false;
    }

    ESP_LOGI(TAG, "USB device at addr %u: %04x:%04x", dev_addr, desc->idVendor, desc->idProduct);

    if (desc->idVendor != ZTE_VID || desc->idProduct != ZTE_CDROM_PID) {
        usb_host_device_close(s_client, dev);
        return false;
    }

    const usb_config_desc_t *cfg = NULL;
    if (usb_host_get_active_config_descriptor(dev, &cfg) != ESP_OK || cfg == NULL) {
        ESP_LOGE(TAG, "No active config descriptor");
        usb_host_device_close(s_client, dev);
        return false;
    }

    uint8_t itf_num = 0, ep_out = 0, ep_in = 0;
    uint16_t mps = 0;
    if (!find_msc_interface(cfg, &itf_num, &ep_out, &ep_in, &mps)) {
        ESP_LOGE(TAG, "No MSC interface with bulk endpoints found");
        usb_host_device_close(s_client, dev);
        return false;
    }

    ESP_LOGI(TAG, "MSC interface %u: OUT 0x%02x, IN 0x%02x, MPS %u",
             itf_num, ep_out, ep_in, mps);

    err = usb_host_interface_claim(s_client, dev, itf_num, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "interface claim failed: %s", esp_err_to_name(err));
        usb_host_device_close(s_client, dev);
        return false;
    }

    uint8_t csw[CSW_LEN] = {0};

    ESP_LOGI(TAG, "Sending standard eject: prepare (0x1E)");
    esp_err_t prep = bulk_transfer(dev, ep_out, mps, s_eject_prepare, CBW_LEN, NULL, 0, 1000);
    if (prep == ESP_ERR_TIMEOUT) {
        ESP_LOGW(TAG, "prepare timed out; not sending eject");
    } else {
        if (prep == ESP_OK) {
            /* CSW is optional; some devices disconnect immediately. */
            bulk_transfer(dev, ep_in, mps, NULL, 0, csw, CSW_LEN, 1500);
        }

        vTaskDelay(pdMS_TO_TICKS(200));
        ESP_LOGI(TAG, "Sending standard eject: eject (0x1B)");
        if (bulk_transfer(dev, ep_out, mps, s_eject_go, CBW_LEN, NULL, 0, 1000) == ESP_OK) {
            bulk_transfer(dev, ep_in, mps, NULL, 0, csw, CSW_LEN, 1500);
        }
    }

    usb_host_interface_release(s_client, dev, itf_num);
    usb_host_device_close(s_client, dev);
    return true;
}

/* ------------------------------------------------------------------------- */
/* Tasks                                                                      */
/* ------------------------------------------------------------------------- */

static void client_event_cb(const usb_host_client_event_msg_t *event, void *arg)
{
    (void)arg;

    if (event->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
        uint8_t addr = event->new_dev.address;
        xQueueSend(s_dev_queue, &addr, 0);
    }
}

static void usb_event_task(void *arg)
{
    (void)arg;
    while (true) {
        usb_host_client_handle_events(s_client, portMAX_DELAY);
    }
}

static void modeswitch_task(void *arg)
{
    (void)arg;
    uint8_t addr;

    while (true) {
        if (xQueueReceive(s_dev_queue, &addr, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        /*
         * One attempt only. The first standard-eject sequence is enough on
         * this stick; retrying while it is mid-switch just makes it reset
         * again. A non-1225 personality returns false immediately.
         */
        eject_once(addr);
    }
}

/* ------------------------------------------------------------------------- */
/* Public                                                                     */
/* ------------------------------------------------------------------------- */

esp_err_t modem_modeswitch_start(void)
{
    s_dev_queue = xQueueCreate(8, sizeof(uint8_t));
    if (s_dev_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }

    usb_host_client_config_t client_cfg = {
        .is_synchronous = false,
        .max_num_event_msg = 8,
        .async = {
            .client_event_callback = client_event_cb,
            .callback_arg = NULL,
        },
    };

    esp_err_t err = usb_host_client_register(&client_cfg, &s_client);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "usb_host_client_register failed: %s", esp_err_to_name(err));
        return err;
    }

    if (xTaskCreate(usb_event_task, "usb_evt", 4096, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(modeswitch_task, "zero_cd", 4096, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    /*
     * A client only receives NEW_DEV for devices enumerated after it
     * registers. Pick up anything that was already plugged in at boot.
     */
    uint8_t present[8];
    int count = 0;
    if (usb_host_device_addr_list_fill(sizeof(present), present, &count) == ESP_OK) {
        for (int i = 0; i < count; i++) {
            xQueueSend(s_dev_queue, &present[i], 0);
        }
    }

    ESP_LOGI(TAG, "Watching for %04x:%04x (CD-ROM) to eject", ZTE_VID, ZTE_CDROM_PID);
    return ESP_OK;
}
