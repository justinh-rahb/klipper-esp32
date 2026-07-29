#!/bin/sh
# Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
# Distributed under the terms of the GNU GPLv3 license.

set -eu

build_dir="$(mktemp -d "${TMPDIR:-/tmp}/klipper-frame-test.XXXXXX")"
trap 'rm -rf "$build_dir"' EXIT HUP INT TERM

"${CC:-cc}" -std=c11 -Wall -Wextra -Werror \
    -Icomponents/klipper/board \
    components/klipper/board/transport_frame.c \
    tests/test_transport_frame.c -o "$build_dir/test_transport_frame"
"$build_dir/test_transport_frame"
