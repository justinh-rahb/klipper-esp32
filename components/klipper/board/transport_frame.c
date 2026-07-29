// Wire framing shared by packet-oriented Klipper transports.
//
// Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include <string.h>

#include "transport_frame.h"

#define FRAME_MAGIC_0 0x4b
#define FRAME_MAGIC_1 0x57

#define OFFSET_MAGIC_0 0
#define OFFSET_MAGIC_1 1
#define OFFSET_VERSION 2
#define OFFSET_TYPE 3
#define OFFSET_FLAGS 4
#define OFFSET_SOURCE 5
#define OFFSET_DESTINATION 7
#define OFFSET_SEQUENCE 9
#define OFFSET_ACKNOWLEDGEMENT 11
#define OFFSET_PAYLOAD_LENGTH 13

static void
write_u16(uint8_t *destination, uint16_t value)
{
    destination[0] = value;
    destination[1] = value >> 8;
}

static uint16_t
read_u16(const uint8_t *source)
{
    return source[0] | ((uint16_t)source[1] << 8);
}

// This is the same CRC-16/CCITT calculation used by Klipper's inner protocol.
// Keeping it local gives the outer datagram codec a const-safe, size_t API and
// lets the codec remain independent from Klipper's stream parser.
static uint16_t
frame_crc16(const uint8_t *buffer, size_t length)
{
    uint16_t crc = 0xffff;
    while (length--) {
        uint8_t data = *buffer++;
        data ^= crc & 0xff;
        data ^= data << 4;
        crc = ((((uint16_t)data << 8) | (crc >> 8))
               ^ (uint8_t)(data >> 4) ^ ((uint16_t)data << 3));
    }
    return crc;
}

static int
frame_type_valid(uint8_t type)
{
    return type >= TRANSPORT_FRAME_DATA && type <= TRANSPORT_FRAME_RESET;
}

int
transport_frame_encode(uint8_t *destination, size_t destination_size,
                       const struct transport_frame *frame)
{
    if (!destination || !frame)
        return TRANSPORT_FRAME_ERROR_ARGUMENT;
    if (!frame_type_valid(frame->type))
        return TRANSPORT_FRAME_ERROR_TYPE;
    if (frame->payload_length > TRANSPORT_FRAME_PAYLOAD_MAX)
        return TRANSPORT_FRAME_ERROR_SIZE;

    size_t encoded_length = TRANSPORT_FRAME_OVERHEAD + frame->payload_length;
    if (destination_size < encoded_length)
        return TRANSPORT_FRAME_ERROR_SIZE;

    destination[OFFSET_MAGIC_0] = FRAME_MAGIC_0;
    destination[OFFSET_MAGIC_1] = FRAME_MAGIC_1;
    destination[OFFSET_VERSION] = TRANSPORT_FRAME_VERSION;
    destination[OFFSET_TYPE] = frame->type;
    destination[OFFSET_FLAGS] = frame->flags;
    write_u16(&destination[OFFSET_SOURCE], frame->source);
    write_u16(&destination[OFFSET_DESTINATION], frame->destination);
    write_u16(&destination[OFFSET_SEQUENCE], frame->sequence);
    write_u16(&destination[OFFSET_ACKNOWLEDGEMENT], frame->acknowledgement);
    destination[OFFSET_PAYLOAD_LENGTH] = frame->payload_length;
    memcpy(&destination[TRANSPORT_FRAME_HEADER_SIZE], frame->payload,
           frame->payload_length);

    uint16_t crc = frame_crc16(destination, encoded_length - 2);
    write_u16(&destination[encoded_length - 2], crc);
    return encoded_length;
}

int
transport_frame_decode(struct transport_frame *frame, const uint8_t *source,
                       size_t source_length)
{
    if (!frame || !source)
        return TRANSPORT_FRAME_ERROR_ARGUMENT;
    if (source_length < TRANSPORT_FRAME_OVERHEAD)
        return TRANSPORT_FRAME_ERROR_SIZE;
    if (source[OFFSET_MAGIC_0] != FRAME_MAGIC_0
        || source[OFFSET_MAGIC_1] != FRAME_MAGIC_1)
        return TRANSPORT_FRAME_ERROR_MAGIC;
    if (source[OFFSET_VERSION] != TRANSPORT_FRAME_VERSION)
        return TRANSPORT_FRAME_ERROR_VERSION;
    if (!frame_type_valid(source[OFFSET_TYPE]))
        return TRANSPORT_FRAME_ERROR_TYPE;

    uint8_t payload_length = source[OFFSET_PAYLOAD_LENGTH];
    if (payload_length > TRANSPORT_FRAME_PAYLOAD_MAX
        || source_length != TRANSPORT_FRAME_OVERHEAD + payload_length)
        return TRANSPORT_FRAME_ERROR_SIZE;

    uint16_t actual_crc = frame_crc16(source, source_length - 2);
    uint16_t expected_crc = read_u16(&source[source_length - 2]);
    if (actual_crc != expected_crc)
        return TRANSPORT_FRAME_ERROR_CRC;

    frame->type = source[OFFSET_TYPE];
    frame->flags = source[OFFSET_FLAGS];
    frame->source = read_u16(&source[OFFSET_SOURCE]);
    frame->destination = read_u16(&source[OFFSET_DESTINATION]);
    frame->sequence = read_u16(&source[OFFSET_SEQUENCE]);
    frame->acknowledgement = read_u16(&source[OFFSET_ACKNOWLEDGEMENT]);
    frame->payload_length = payload_length;
    memcpy(frame->payload, &source[TRANSPORT_FRAME_HEADER_SIZE],
           payload_length);
    return TRANSPORT_FRAME_OK;
}
