// Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
// Distributed under the terms of the GNU GPLv3 license.

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "transport_frame.h"

static struct transport_frame
example_frame(void)
{
    struct transport_frame frame = {
        .type = TRANSPORT_FRAME_DATA,
        .flags = TRANSPORT_FRAME_ACK_REQUIRED,
        .source = 0x1234,
        .destination = 0xabcd,
        .sequence = 0xfffe,
        .acknowledgement = 0x4567,
        .payload_length = 5,
        .payload = { 0x05, 0x10, 0x20, 0x30, 0x7e },
    };
    return frame;
}

static void
test_round_trip_and_layout(void)
{
    struct transport_frame source = example_frame();
    struct transport_frame decoded = {};
    uint8_t encoded[TRANSPORT_FRAME_ENCODED_MAX] = {};

    int length = transport_frame_encode(encoded, sizeof(encoded), &source);
    assert(length == TRANSPORT_FRAME_OVERHEAD + source.payload_length);
    assert(encoded[0] == 0x4b);
    assert(encoded[1] == 0x57);
    assert(encoded[2] == TRANSPORT_FRAME_VERSION);
    assert(encoded[3] == TRANSPORT_FRAME_DATA);
    assert(encoded[4] == TRANSPORT_FRAME_ACK_REQUIRED);
    assert(encoded[5] == 0x34 && encoded[6] == 0x12);
    assert(encoded[7] == 0xcd && encoded[8] == 0xab);
    assert(encoded[9] == 0xfe && encoded[10] == 0xff);
    assert(encoded[11] == 0x67 && encoded[12] == 0x45);
    assert(encoded[13] == source.payload_length);

    assert(transport_frame_decode(&decoded, encoded, length)
           == TRANSPORT_FRAME_OK);
    assert(decoded.type == source.type);
    assert(decoded.flags == source.flags);
    assert(decoded.source == source.source);
    assert(decoded.destination == source.destination);
    assert(decoded.sequence == source.sequence);
    assert(decoded.acknowledgement == source.acknowledgement);
    assert(decoded.payload_length == source.payload_length);
    assert(!memcmp(decoded.payload, source.payload, source.payload_length));
}

static void
test_empty_control_frame(void)
{
    const struct transport_frame source = {
        .type = TRANSPORT_FRAME_HEARTBEAT,
        .source = TRANSPORT_PEER_COORDINATOR,
        .destination = TRANSPORT_PEER_BROADCAST,
    };
    struct transport_frame decoded = {};
    uint8_t encoded[TRANSPORT_FRAME_OVERHEAD];

    int length = transport_frame_encode(encoded, sizeof(encoded), &source);
    assert(length == TRANSPORT_FRAME_OVERHEAD);
    assert(transport_frame_decode(&decoded, encoded, length)
           == TRANSPORT_FRAME_OK);
    assert(decoded.type == TRANSPORT_FRAME_HEARTBEAT);
    assert(decoded.payload_length == 0);
}

static void
test_rejections(void)
{
    struct transport_frame source = example_frame();
    struct transport_frame decoded = {};
    uint8_t encoded[TRANSPORT_FRAME_ENCODED_MAX] = {};
    int length = transport_frame_encode(encoded, sizeof(encoded), &source);
    assert(length > 0);

    encoded[0] ^= 1;
    assert(transport_frame_decode(&decoded, encoded, length)
           == TRANSPORT_FRAME_ERROR_MAGIC);
    encoded[0] ^= 1;

    encoded[2]++;
    assert(transport_frame_decode(&decoded, encoded, length)
           == TRANSPORT_FRAME_ERROR_VERSION);
    encoded[2]--;

    encoded[TRANSPORT_FRAME_HEADER_SIZE] ^= 1;
    assert(transport_frame_decode(&decoded, encoded, length)
           == TRANSPORT_FRAME_ERROR_CRC);
    encoded[TRANSPORT_FRAME_HEADER_SIZE] ^= 1;

    assert(transport_frame_decode(&decoded, encoded, length - 1)
           == TRANSPORT_FRAME_ERROR_SIZE);
    assert(transport_frame_decode(&decoded, encoded, length + 1)
           == TRANSPORT_FRAME_ERROR_SIZE);
    assert(transport_frame_encode(encoded, TRANSPORT_FRAME_OVERHEAD, &source)
           == TRANSPORT_FRAME_ERROR_SIZE);

    source.type = 0xff;
    assert(transport_frame_encode(encoded, sizeof(encoded), &source)
           == TRANSPORT_FRAME_ERROR_TYPE);
}

int
main(void)
{
    test_round_trip_and_layout();
    test_empty_control_frame();
    test_rejections();
    puts("transport frame tests passed");
    return 0;
}
