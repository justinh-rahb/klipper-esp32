// Framed reliable ESP-NOW link and byte-stream interface.
//
// Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
// Distributed under the terms of the GNU GPLv3 license.

#ifndef __ESP32_ESPNOW_LINK_H
#define __ESP32_ESPNOW_LINK_H

#include <stddef.h>
#include <stdint.h>

int espnow_link_start(void);
int espnow_stream_read(uint8_t *buffer, size_t length);
int espnow_stream_write(const uint8_t *buffer, size_t length);

#endif // espnow_link.h
