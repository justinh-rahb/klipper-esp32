#!/usr/bin/env python3
# Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
# Distributed under the terms of the GNU GPLv3 license.

"""Validate the minimal Klipper MCU dictionary emitted by a profile build."""

import argparse
import json
from pathlib import Path


REQUIRED_COMMANDS = {
    "allocate_oids count=%c",
    "config_analog_in oid=%c pin=%u",
    "config_digital_out oid=%c pin=%u value=%c default_value=%c max_duration=%u",
    "config_reset",
    "emergency_stop",
    "finalize_config crc=%u",
    "get_clock",
    "get_config",
    "get_uptime",
    "identify offset=%u count=%c",
    "query_analog_in oid=%c clock=%u sample_ticks=%u sample_count=%c rest_ticks=%u min_value=%hu max_value=%hu range_check_count=%c",
    "queue_digital_out oid=%c clock=%u on_ticks=%u",
    "reset",
    "set_digital_out_pwm_cycle oid=%c cycle_ticks=%u",
    "update_digital_out oid=%c value=%c",
}

REQUIRED_RESPONSES = {
    "analog_in_state oid=%c next_clock=%u value=%hu",
    "clock clock=%u",
    "config is_config=%c crc=%u is_shutdown=%c move_count=%hu",
    "identify_response offset=%u data=%.*s",
    "shutdown clock=%u static_string_id=%hu",
    "uptime high=%u clock=%u",
}

DEV_NEOPIXEL_COMMANDS = {
    "config_neopixel oid=%c pin=%u data_size=%hu bit_max_ticks=%u reset_min_ticks=%u",
    "neopixel_send oid=%c",
    "neopixel_update oid=%c pos=%hu data=%*s",
}

BENTOBOX_COMMANDS = {
    "config_i2c oid=%c",
    "config_pwm_out oid=%c pin=%u cycle_ticks=%u value=%hu default_value=%hu max_duration=%u",
    "i2c_read oid=%c reg=%*s read_len=%u",
    "i2c_set_bus oid=%c i2c_bus=%u rate=%u address=%u",
    "i2c_write oid=%c data=%*s",
    "queue_pwm_out oid=%c clock=%u value=%hu",
}


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "dictionary",
        nargs="?",
        type=Path,
        default=Path("build-esp32c3-dev/esp-idf/klipper/klipper.dict"),
    )
    parser.add_argument(
        "--profile",
        choices=(
            "dev",
            "panda",
            "bentobox",
            "espnow-coordinator",
            "espnow-node",
            "espnow-bridge",
            "espnow-remote",
        ),
    )
    parser.add_argument(
        "--target", choices=("esp32", "esp32c3", "esp32s3"), default="esp32c3"
    )
    args = parser.parse_args()

    with args.dictionary.open(encoding="utf-8") as stream:
        dictionary = json.load(stream)

    config = dictionary.get("config", {})
    expected_config = {
        "ADC_MAX": 4095,
        "CLOCK_FREQ": 1_000_000,
        "MCU": args.target,
        "SERIAL_BAUD": 250_000,
    }
    for key, expected in expected_config.items():
        actual = config.get(key)
        if actual != expected:
            raise SystemExit(f"{key}: expected {expected!r}, got {actual!r}")

    pin_ranges = dictionary.get("enumerations", {}).get("pin", {})
    expected_pin_count = {"esp32": 40, "esp32c3": 22, "esp32s3": 49}[
        args.target
    ]
    if pin_ranges.get("GPIO_NUM_0") != [0, expected_pin_count]:
        raise SystemExit(
            f"{args.target} dictionary does not expose GPIO_NUM_0 through "
            f"GPIO_NUM_{expected_pin_count - 1}"
        )

    commands = set(dictionary.get("commands", {}))
    missing_commands = sorted(REQUIRED_COMMANDS - commands)
    if missing_commands:
        raise SystemExit(f"missing commands: {missing_commands}")

    responses = set(dictionary.get("responses", {}))
    missing_responses = sorted(REQUIRED_RESPONSES - responses)
    if missing_responses:
        raise SystemExit(f"missing responses: {missing_responses}")

    static_strings = dictionary.get("enumerations", {}).get(
        "static_string_id", {}
    )
    lockout = "Panda heater safety interlocks not armed"
    if args.profile == "panda" and lockout not in static_strings:
        raise SystemExit("panda profile is missing the heater safety lockout")
    if args.profile != "panda" and lockout in static_strings:
        raise SystemExit(
            f"{args.profile} profile unexpectedly contains Panda hardware code"
        )
    expects_neopixel = (
        args.profile == "dev" and args.target != "esp32"
    ) or args.profile == "espnow-remote"
    if expects_neopixel:
        missing_neopixel = sorted(DEV_NEOPIXEL_COMMANDS - commands)
        if missing_neopixel:
            raise SystemExit(
                f"{args.profile} profile is missing NeoPixel commands: "
                f"{missing_neopixel}"
            )
        if "neopixel_result oid=%c success=%c" not in responses:
            raise SystemExit(
                f"{args.profile} profile is missing the NeoPixel response"
            )
    if args.target == "esp32" and DEV_NEOPIXEL_COMMANDS & commands:
        raise SystemExit("original ESP32 target unexpectedly contains NeoPixel commands")
    if args.profile == "panda" and DEV_NEOPIXEL_COMMANDS & commands:
        raise SystemExit("panda profile unexpectedly contains NeoPixel commands")
    if args.profile == "bentobox":
        missing_bentobox = sorted(BENTOBOX_COMMANDS - commands)
        if missing_bentobox:
            raise SystemExit(
                f"bentobox profile is missing commands: {missing_bentobox}"
            )
        if "i2c_read_response oid=%c response=%*s" not in responses:
            raise SystemExit("bentobox profile is missing the I2C response")
        if config.get("BUS_PINS_i2c0") != "GPIO_NUM_4,GPIO_NUM_5":
            raise SystemExit("bentobox profile has the wrong I2C pins")
        if config.get("PWM_MAX") != 1023:
            raise SystemExit("bentobox profile has the wrong PWM range")
        i2c_buses = dictionary.get("enumerations", {}).get("i2c_bus", {})
        if i2c_buses.get("i2c0") != 0:
            raise SystemExit("bentobox profile is missing hardware I2C bus i2c0")
    espnow_profiles = (
        "espnow-coordinator",
        "espnow-node",
        "espnow-bridge",
        "espnow-remote",
    )
    if args.profile in espnow_profiles:
        if "query_espnow" not in commands:
            raise SystemExit(f"{args.profile} is missing query_espnow")
        status_response = (
            "espnow_status peer=%c tx=%u delivered=%u failed=%u rx=%u ack=%u "
            "data=%u duplicates=%u errors=%u drops=%u rssi=%i"
        )
        if status_response not in responses:
            raise SystemExit(f"{args.profile} is missing espnow_status")
        expected_role = (
            1
            if args.profile in ("espnow-coordinator", "espnow-bridge")
            else 2
        )
        if config.get("ESPNOW_ROLE") != expected_role:
            raise SystemExit(
                f"{args.profile}: expected ESPNOW_ROLE={expected_role}, "
                f"got {config.get('ESPNOW_ROLE')!r}"
            )
        if config.get("ESPNOW_CHANNEL") != 1:
            raise SystemExit(
                f"{args.profile}: expected ESPNOW_CHANNEL=1, "
                f"got {config.get('ESPNOW_CHANNEL')!r}"
            )
        if config.get("ESPNOW_ACK_TIMEOUT_MS") != 100:
            raise SystemExit(
                f"{args.profile}: expected ESPNOW_ACK_TIMEOUT_MS=100, "
                f"got {config.get('ESPNOW_ACK_TIMEOUT_MS')!r}"
            )
        if config.get("ESPNOW_MAX_RETRIES") != 3:
            raise SystemExit(
                f"{args.profile}: expected ESPNOW_MAX_RETRIES=3, "
                f"got {config.get('ESPNOW_MAX_RETRIES')!r}"
            )
        if "query_espnow_reliability" not in commands:
            raise SystemExit(
                f"{args.profile} is missing query_espnow_reliability"
            )
        reliability_response = (
            "espnow_reliability retries=%u timeouts=%u busy=%u unmatched=%u"
        )
        if reliability_response not in responses:
            raise SystemExit(
                f"{args.profile} is missing espnow_reliability"
            )
        ping_commands = {
            "espnow_ping token=%u",
            "espnow_timeout_probe token=%u",
            "query_espnow_ping",
        }
        if args.profile in ("espnow-coordinator", "espnow-bridge"):
            missing_ping = sorted(ping_commands - commands)
            if missing_ping:
                raise SystemExit(
                    f"{args.profile} is missing commands: {missing_ping}"
                )
            if "espnow_ping_status token=%u received=%c" not in responses:
                raise SystemExit(
                    f"{args.profile} is missing espnow_ping_status"
                )
        elif ping_commands & commands:
            raise SystemExit(
                f"{args.profile} unexpectedly contains coordinator ping commands"
            )
        expected_stream = (
            1 if args.profile in ("espnow-bridge", "espnow-remote") else 0
        )
        if config.get("ESPNOW_STREAM") != expected_stream:
            raise SystemExit(
                f"{args.profile}: expected ESPNOW_STREAM={expected_stream}, "
                f"got {config.get('ESPNOW_STREAM')!r}"
            )

    print(
        f"validated {args.dictionary}: "
        f"{len(commands)} commands, {len(responses)} responses"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
