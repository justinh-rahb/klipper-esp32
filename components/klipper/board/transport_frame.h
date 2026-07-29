// Wire framing shared by packet-oriented Klipper transports.
//
// Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#ifndef __ESP32_TRANSPORT_FRAME_H
#define __ESP32_TRANSPORT_FRAME_H

#include <stddef.h>
#include <stdint.h>

#define TRANSPORT_FRAME_VERSION 1
#define TRANSPORT_FRAME_HEADER_SIZE 14
#define TRANSPORT_FRAME_TRAILER_SIZE 2
#define TRANSPORT_FRAME_OVERHEAD \
    (TRANSPORT_FRAME_HEADER_SIZE + TRANSPORT_FRAME_TRAILER_SIZE)
#define TRANSPORT_FRAME_PAYLOAD_MAX 192
#define TRANSPORT_FRAME_ENCODED_MAX \
    (TRANSPORT_FRAME_OVERHEAD + TRANSPORT_FRAME_PAYLOAD_MAX)

#define TRANSPORT_PEER_COORDINATOR 0x0000
#define TRANSPORT_PEER_BROADCAST 0xffff

enum transport_frame_type {
    TRANSPORT_FRAME_DATA = 1,
    TRANSPORT_FRAME_ACK = 2,
    TRANSPORT_FRAME_HELLO = 3,
    TRANSPORT_FRAME_HEARTBEAT = 4,
    TRANSPORT_FRAME_RESET = 5,
};

enum transport_frame_flags {
    TRANSPORT_FRAME_ACK_REQUIRED = 1 << 0,
    TRANSPORT_FRAME_RETRANSMIT = 1 << 1,
};

enum transport_frame_result {
    TRANSPORT_FRAME_OK = 0,
    TRANSPORT_FRAME_ERROR_ARGUMENT = -1,
    TRANSPORT_FRAME_ERROR_SIZE = -2,
    TRANSPORT_FRAME_ERROR_MAGIC = -3,
    TRANSPORT_FRAME_ERROR_VERSION = -4,
    TRANSPORT_FRAME_ERROR_TYPE = -5,
    TRANSPORT_FRAME_ERROR_CRC = -6,
};

struct transport_frame {
    uint8_t type;
    uint8_t flags;
    uint16_t source;
    uint16_t destination;
    uint16_t sequence;
    uint16_t acknowledgement;
    uint8_t payload_length;
    uint8_t payload[TRANSPORT_FRAME_PAYLOAD_MAX];
};

// Encode a frame into caller-owned storage. Returns the encoded length or a
// negative transport_frame_result.
int transport_frame_encode(uint8_t *destination, size_t destination_size,
                           const struct transport_frame *frame);

// Decode and validate one complete datagram. Returns TRANSPORT_FRAME_OK or a
// negative transport_frame_result. Trailing bytes are rejected.
int transport_frame_decode(struct transport_frame *frame,
                           const uint8_t *source, size_t source_length);

#endif // transport_frame.h
