// Common Klipper console transport operations.
//
// Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include <errno.h>
#include <limits.h>

#include "transport.h"

int
transport_start(const struct klipper_transport *transport)
{
    if (!transport || !transport->start || !transport->read
        || !transport->write)
        return -EINVAL;
    return transport->start(transport->context);
}

int
transport_read(const struct klipper_transport *transport, uint8_t *buffer,
               size_t length)
{
    if (!transport || !transport->read || (!buffer && length))
        return -EINVAL;
    if (length > INT_MAX)
        return -EOVERFLOW;
    return transport->read(transport->context, buffer, length);
}

int
transport_write_all(const struct klipper_transport *transport,
                    const uint8_t *buffer, size_t length)
{
    if (!transport || !transport->write || (!buffer && length))
        return -EINVAL;
    if (length > INT_MAX)
        return -EOVERFLOW;

    size_t sent = 0;
    while (sent < length) {
        int ret = transport->write(transport->context, buffer + sent,
                                   length - sent);
        if (ret <= 0)
            return sent ? (int)sent : ret;
        if ((size_t)ret > length - sent)
            return -EPROTO;
        sent += ret;
    }
    return (int)sent;
}
