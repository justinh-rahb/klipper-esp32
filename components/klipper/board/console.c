// ESP32 Klipper console using a configurable byte-stream transport.
//
// Based on Klipper's Linux console by Kevin O'Connor and contributors.
// Copyright (C) 2024 Nikhil Robinson <nikhil@techprogeny.com>
// Copyright (C) 2026 Justin Hayes <justinh@rahb.ca> (ESP32-family adaptation)
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include <string.h>

#include "autoconf.h"
#include "board/internal.h"
#include "board/serial_irq.h"
#include "board/transport.h"
#include "command.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sched.h"

#ifndef CONFIG_KLIPPER_CONSOLE_RX_BUFFER_SIZE
#define CONFIG_KLIPPER_CONSOLE_RX_BUFFER_SIZE 4096
#endif

static volatile uint8_t console_active;
static volatile uint8_t tx_pending;
static const struct klipper_transport *console_transport;

// Compatibility stubs retained for board/internal.h users.
void report_errno(char *where, int rc) { (void)where; (void)rc; }
int set_non_blocking(int fd) { (void)fd; return 0; }
int set_close_on_exec(int fd) { (void)fd; return 0; }

int
console_setup(char *name)
{
    (void)name;
    console_transport = transport_default();
    int ret = transport_start(console_transport);
    if (ret)
        return ret;

    console_active = 1;
    tx_pending = 0;
    return 0;
}

void
serial_enable_tx_irq(void)
{
    tx_pending = 1;
    sched_wake_tasks();
}

void
console_io_task(void)
{
    if (!console_active)
        return;

    uint8_t rxbuf[CONFIG_KLIPPER_CONSOLE_RX_BUFFER_SIZE];
    int count = transport_read(console_transport, rxbuf, sizeof(rxbuf));
    for (int i = 0; i < count; i++)
        serial_rx_byte(rxbuf[i]);

    if (!tx_pending)
        return;

    tx_pending = 0;
    uint8_t txbuf[MESSAGE_MAX];
    int len = 0;
    uint8_t byte;
    while (len < (int)sizeof(txbuf) && serial_get_tx_byte(&byte) >= 0)
        txbuf[len++] = byte;
    if (len)
        transport_write_all(console_transport, txbuf, len);
    if (len == (int)sizeof(txbuf)) {
        // The generic transmit buffer may contain another packet. A harmless
        // extra pass is preferable to consuming a byte merely to probe it.
        tx_pending = 1;
        sched_wake_tasks();
    }
}
DECL_TASK(console_io_task);

void
console_shutdown(void)
{
    // Keep transport alive so the host can retrieve the shutdown reason and
    // issue config_reset. Klipper itself rejects non-shutdown commands.
}
DECL_SHUTDOWN(console_shutdown);

void
console_sleep(void)
{
    if (!console_active)
        vTaskDelay(pdMS_TO_TICKS(100));
}
