#!/bin/sh
# Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
# Distributed under the terms of the GNU GPLv3 license.

set -eu

build_dir="$(mktemp -d "${TMPDIR:-/tmp}/klipper-transport-test.XXXXXX")"
trap 'rm -rf "$build_dir"' EXIT HUP INT TERM

"${CC:-cc}" -std=c11 -Wall -Wextra -Werror \
    -Icomponents/klipper/board \
    components/klipper/board/transport.c tests/test_transport.c \
    -o "$build_dir/test_transport"
"$build_dir/test_transport"
