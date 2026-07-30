#!/usr/bin/env python3
# Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
# Distributed under the terms of the GNU GPLv3 license.

"""Query the experimental ESP-NOW link through the wired Klipper console."""

import argparse
import json
import time
import zlib

import serial

import probe_mcu as pm

PING_TOKEN = 0x53C30001


def query(device, timeout, open_delay):
    port = serial.Serial(
        baudrate=250_000, timeout=0.05, exclusive=True, port=None
    )
    # Keep the native USB Serial/JTAG boot strap inactive. DTR=False puts the
    # tested ESP32-S3 and ESP32-C3 boards in their ROM downloader.
    port.dtr = True
    port.rts = False
    port.port = device
    with port:
        time.sleep(open_delay)
        port.reset_input_buffer()
        receive_buffer = bytearray()
        raw_dictionary, sequence = pm.identify(
            port, timeout, receive_buffer
        )
        protocol = pm.msgproto.MessageParser()
        protocol.process_identify(raw_dictionary)
        dictionary = json.loads(zlib.decompress(raw_dictionary))
        config = dictionary["config"]
        ping_status = {}
        if config.get("ESPNOW_ROLE") == 1:
            sequence = pm.send_command(
                port,
                protocol,
                sequence,
                "espnow_ping token=%u",
                timeout,
                receive_buffer,
                token=PING_TOKEN,
            )
            time.sleep(0.25)
            pong, sequence = pm.request(
                port,
                protocol,
                sequence,
                "query_espnow_ping",
                "espnow_ping_status",
                timeout,
                receive_buffer,
            )
            ping_status = {
                "pong": pong["token"],
                "pong_received": pong["received"],
            }
            before_timeout, sequence = pm.request(
                port,
                protocol,
                sequence,
                "query_espnow_reliability",
                "espnow_reliability",
                timeout,
                receive_buffer,
            )
            sequence = pm.send_command(
                port,
                protocol,
                sequence,
                "espnow_timeout_probe token=%u",
                timeout,
                receive_buffer,
                token=PING_TOKEN ^ 0xFFFFFFFF,
            )
            timeout_seconds = (
                config["ESPNOW_ACK_TIMEOUT_MS"]
                * (config["ESPNOW_MAX_RETRIES"] + 1)
                / 1000.0
            )
            time.sleep(timeout_seconds + 0.15)
            after_timeout, sequence = pm.request(
                port,
                protocol,
                sequence,
                "query_espnow_reliability",
                "espnow_reliability",
                timeout,
                receive_buffer,
            )
            ping_status.update({
                "retry_delta": (
                    after_timeout["retries"] - before_timeout["retries"]
                ),
                "timeout_delta": (
                    after_timeout["timeouts"] - before_timeout["timeouts"]
                ),
            })
        status, sequence = pm.request(
            port,
            protocol,
            sequence,
            "query_espnow",
            "espnow_status",
            timeout,
            receive_buffer,
        )
        reliability, sequence = pm.request(
            port,
            protocol,
            sequence,
            "query_espnow_reliability",
            "espnow_reliability",
            timeout,
            receive_buffer,
        )

    return {
        "device": device,
        "mcu": config.get("MCU"),
        "role": config.get("ESPNOW_ROLE"),
        "channel": config.get("ESPNOW_CHANNEL"),
        "ack_timeout_ms": config.get("ESPNOW_ACK_TIMEOUT_MS"),
        "max_retries": config.get("ESPNOW_MAX_RETRIES"),
        **ping_status,
        **{key: value for key, value in status.items()
           if not key.startswith("#")},
        **{key: value for key, value in reliability.items()
           if not key.startswith("#")},
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("devices", nargs="+")
    parser.add_argument("--timeout", type=float, default=5.0)
    parser.add_argument("--open-delay", type=float, default=1.0)
    parser.add_argument(
        "--settle-seconds",
        type=float,
        default=3.0,
        help="time for discovery and heartbeats before querying",
    )
    args = parser.parse_args()

    time.sleep(args.settle_seconds)
    statuses = [
        query(device, args.timeout, args.open_delay)
        for device in args.devices
    ]
    for status in statuses:
        print(json.dumps(status, sort_keys=True))

    if not all(status["peer"] and status["rx"] and status["ack"]
               for status in statuses):
        raise SystemExit("ESP-NOW link did not reach bidirectional ACK state")
    coordinator = next(
        (status for status in statuses if status["role"] == 1), None
    )
    if coordinator is None:
        raise SystemExit("ESP-NOW coordinator was not queried")
    if (not coordinator.get("pong_received")
            or coordinator.get("pong") != PING_TOKEN):
        raise SystemExit("ESP-NOW payload echo did not preserve the ping token")
    if (coordinator.get("retry_delta") != coordinator["max_retries"]
            or coordinator.get("timeout_delta") != 1):
        raise SystemExit(
            "ESP-NOW timeout probe did not exhaust its retry limit exactly once"
        )


if __name__ == "__main__":
    main()
