#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Tests that need no stick, no root and no firmware.

set -euo pipefail

here=$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

${CC:-cc} -Wall -Wextra -g -fsanitize=address,undefined -o "$tmp/protocol" "$here/protocol.c"
"$tmp/protocol"
python3 "$here/extractor.py"
