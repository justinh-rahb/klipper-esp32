// Transparent USB Serial/JTAG to reliable ESP-NOW byte-stream bridge.
//
// Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
// Distributed under the terms of the GNU GPLv3 license.

#include "esp_task_wdt.h"
#include "espnow_bridge.h"
#include "espnow_link.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "transport.h"
#include "transport_frame.h"

void
espnow_bridge_main(void)
{
    const struct klipper_transport *usb = transport_default();
    ESP_ERROR_CHECK(transport_start(usb));
    ESP_ERROR_CHECK(espnow_link_start());

    uint8_t usb_to_radio[TRANSPORT_FRAME_PAYLOAD_MAX];
    size_t usb_to_radio_length = 0;
    size_t usb_to_radio_sent = 0;
    uint8_t radio_to_usb[TRANSPORT_FRAME_PAYLOAD_MAX];
    size_t radio_to_usb_length = 0;
    size_t radio_to_usb_sent = 0;

    for (;;) {
        if (usb_to_radio_sent == usb_to_radio_length) {
            int count = transport_read(
                usb, usb_to_radio, sizeof(usb_to_radio));
            usb_to_radio_length = count > 0 ? count : 0;
            usb_to_radio_sent = 0;
        }
        if (usb_to_radio_sent < usb_to_radio_length) {
            int count = espnow_stream_write(
                usb_to_radio + usb_to_radio_sent,
                usb_to_radio_length - usb_to_radio_sent);
            if (count > 0)
                usb_to_radio_sent += count;
        }

        if (radio_to_usb_sent == radio_to_usb_length) {
            int count = espnow_stream_read(
                radio_to_usb, sizeof(radio_to_usb));
            radio_to_usb_length = count > 0 ? count : 0;
            radio_to_usb_sent = 0;
        }
        if (radio_to_usb_sent < radio_to_usb_length) {
            int count = transport_write_all(
                usb, radio_to_usb + radio_to_usb_sent,
                radio_to_usb_length - radio_to_usb_sent);
            if (count > 0)
                radio_to_usb_sent += count;
        }

        esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}
