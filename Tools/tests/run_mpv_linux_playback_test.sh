#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
test_dir=$(mktemp -d)
trap 'rm -rf "$test_dir"' EXIT

mkdir "$test_dir/locales"
localedef -i de_DE -f UTF-8 "$test_dir/locales/de_DE.UTF-8"
python3 - "$test_dir/clip.y4m" <<'PY'
from pathlib import Path
import sys

red = bytes([82]) * (64 * 64) + bytes([90]) * (32 * 32) + bytes([240]) * (32 * 32)
Path(sys.argv[1]).write_bytes(b"YUV4MPEG2 W64 H64 F5:1 Ip A1:1 C420jpeg\n" + (b"FRAME\n" + red) * 5)
PY

# Use the same vendored headers as Chataigne, with the system library that
# the AppImage will bundle. On Jammy this exercises the older libmpv ABI.
"${CXX:-c++}" -std=c++17 -Wall -Wextra -pthread \
    -I"$root/External/mpv/include" -I"$root/Source" \
    "$root/Tools/tests/mpv_linux_playback_test.cpp" \
    $(pkg-config --cflags --libs mpv gl x11) -o "$test_dir/mpv-playback"

LOCPATH="$test_dir/locales" LC_ALL=de_DE.UTF-8 LIBGL_ALWAYS_SOFTWARE=1 \
    timeout 30s xvfb-run -a "$test_dir/mpv-playback" "$test_dir/clip.y4m"
