// Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
// Distributed under the terms of the GNU GPLv3 license.

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "transport.h"

struct loopback {
    uint8_t buffer[32];
    size_t read_pos;
    size_t write_pos;
    size_t max_write;
    int started;
};

static int
loopback_start(void *context)
{
    struct loopback *loop = context;
    loop->started++;
    return 0;
}

static int
loopback_read(void *context, uint8_t *buffer, size_t length)
{
    struct loopback *loop = context;
    size_t available = loop->write_pos - loop->read_pos;
    if (length > available)
        length = available;
    memcpy(buffer, loop->buffer + loop->read_pos, length);
    loop->read_pos += length;
    return length;
}

static int
loopback_write(void *context, const uint8_t *buffer, size_t length)
{
    struct loopback *loop = context;
    if (length > loop->max_write)
        length = loop->max_write;
    assert(length <= sizeof(loop->buffer) - loop->write_pos);
    memcpy(loop->buffer + loop->write_pos, buffer, length);
    loop->write_pos += length;
    return length;
}

static void
test_loopback_and_short_writes(void)
{
    struct loopback loop = { .max_write = 2 };
    const struct klipper_transport transport = {
        .name = "loopback",
        .context = &loop,
        .start = loopback_start,
        .read = loopback_read,
        .write = loopback_write,
    };
    const uint8_t message[] = { 0x05, 0x10, 0x20, 0x30, 0x40 };
    uint8_t received[sizeof(message)] = {};

    assert(transport_start(&transport) == 0);
    assert(loop.started == 1);
    assert(transport_write_all(&transport, message, sizeof(message))
           == (int)sizeof(message));
    assert(loop.write_pos == sizeof(message));
    assert(transport_read(&transport, received, sizeof(received))
           == (int)sizeof(received));
    assert(!memcmp(received, message, sizeof(message)));
}

static int
stalled_write(void *context, const uint8_t *buffer, size_t length)
{
    (void)context;
    (void)buffer;
    (void)length;
    return 0;
}

static void
test_validation_and_stalled_write(void)
{
    const struct klipper_transport stalled = {
        .name = "stalled",
        .start = loopback_start,
        .read = loopback_read,
        .write = stalled_write,
    };
    const uint8_t byte = 0x7e;

    assert(transport_start(NULL) == -EINVAL);
    assert(transport_read(NULL, NULL, 0) == -EINVAL);
    assert(transport_write_all(&stalled, &byte, 1) == 0);
}

int
main(void)
{
    test_loopback_and_short_writes();
    test_validation_and_stalled_write();
    puts("transport tests passed");
    return 0;
}
