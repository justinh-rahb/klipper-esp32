// Klipper console transport abstraction for ESP32-family targets.
//
// Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#ifndef __ESP32_TRANSPORT_H
#define __ESP32_TRANSPORT_H

#include <stddef.h>
#include <stdint.h>

struct klipper_transport {
    const char *name;
    void *context;
    int (*start)(void *context);
    int (*read)(void *context, uint8_t *buffer, size_t length);
    int (*write)(void *context, const uint8_t *buffer, size_t length);
};

// Return the transport selected by the ESP-IDF build configuration.
const struct klipper_transport *transport_default(void);

// Common transport operations. Keeping these independent from ESP-IDF makes
// transport behavior testable with an in-memory backend.
int transport_start(const struct klipper_transport *transport);
int transport_read(const struct klipper_transport *transport, uint8_t *buffer,
                   size_t length);
int transport_write_all(const struct klipper_transport *transport,
                        const uint8_t *buffer, size_t length);

#endif // transport.h
