// ESP-IDF UART and USB Serial/JTAG Klipper console transports.
// Direct driver access keeps ESP-IDF VFS and line-ending translation away
// from Klipper's binary framing.
//
// Copyright (C) 2024 Nikhil Robinson <nikhil@techprogeny.com>
// Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include "autoconf.h"
#include "transport.h"

#ifndef CONFIG_KLIPPER_UART_TX_BUFFER_SIZE
#define CONFIG_KLIPPER_UART_TX_BUFFER_SIZE 256
#endif

#if defined(CONFIG_KLIPPER_CONSOLE_ESPNOW)

#include "espnow_link.h"

static int
espnow_transport_start(void *context)
{
    (void)context;
    return espnow_link_start();
}

static int
espnow_transport_read(void *context, uint8_t *buffer, size_t length)
{
    (void)context;
    return espnow_stream_read(buffer, length);
}

static int
espnow_transport_write(void *context, const uint8_t *buffer, size_t length)
{
    (void)context;
    return espnow_stream_write(buffer, length);
}

static const struct klipper_transport configured_transport = {
    .name = "esp-now",
    .start = espnow_transport_start,
    .read = espnow_transport_read,
    .write = espnow_transport_write,
};

#elif defined(CONFIG_KLIPPER_CONSOLE_UART)

#include "driver/uart.h"

static int
uart_transport_start(void *context)
{
    (void)context;
    uart_config_t cfg = {
        .baud_rate = CONFIG_KLIPPER_UART_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_APB,
    };
    ESP_ERROR_CHECK(uart_driver_install(
        CONFIG_KLIPPER_UART_NUM, CONFIG_KLIPPER_UART_RX_BUFFER_SIZE,
        CONFIG_KLIPPER_UART_TX_BUFFER_SIZE, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(CONFIG_KLIPPER_UART_NUM, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(
        CONFIG_KLIPPER_UART_NUM, CONFIG_KLIPPER_UART_TX_PIN,
        CONFIG_KLIPPER_UART_RX_PIN, CONFIG_KLIPPER_UART_RTS_PIN,
        CONFIG_KLIPPER_UART_CTS_PIN));
    return 0;
}

static int
uart_transport_read(void *context, uint8_t *buffer, size_t length)
{
    (void)context;
    return uart_read_bytes(CONFIG_KLIPPER_UART_NUM, buffer, length, 0);
}

static int
uart_transport_write(void *context, const uint8_t *buffer, size_t length)
{
    (void)context;
    return uart_write_bytes(CONFIG_KLIPPER_UART_NUM, buffer, length);
}

static const struct klipper_transport configured_transport = {
    .name = "uart",
    .start = uart_transport_start,
    .read = uart_transport_read,
    .write = uart_transport_write,
};

#elif defined(CONFIG_KLIPPER_CONSOLE_USB_CDC)

#include "driver/usb_serial_jtag.h"
#include "freertos/FreeRTOS.h"

#ifndef CONFIG_KLIPPER_CONSOLE_RX_BUFFER_SIZE
#define CONFIG_KLIPPER_CONSOLE_RX_BUFFER_SIZE 4096
#endif

static int
usb_transport_start(void *context)
{
    (void)context;
    usb_serial_jtag_driver_config_t cfg = {
        .rx_buffer_size = CONFIG_KLIPPER_CONSOLE_RX_BUFFER_SIZE,
        .tx_buffer_size = CONFIG_KLIPPER_UART_TX_BUFFER_SIZE,
    };
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&cfg));
    return 0;
}

static int
usb_transport_read(void *context, uint8_t *buffer, size_t length)
{
    (void)context;
    return usb_serial_jtag_read_bytes(buffer, length, 0);
}

static int
usb_transport_write(void *context, const uint8_t *buffer, size_t length)
{
    (void)context;
    return usb_serial_jtag_write_bytes(buffer, length, pdMS_TO_TICKS(10));
}

static const struct klipper_transport configured_transport = {
    .name = "usb-serial-jtag",
    .start = usb_transport_start,
    .read = usb_transport_read,
    .write = usb_transport_write,
};

#else
#error "A Klipper console transport must be selected"
#endif

const struct klipper_transport *
transport_default(void)
{
    return &configured_transport;
}
