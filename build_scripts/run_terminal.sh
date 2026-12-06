#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SOURCE_DIR="$ROOT/pi_terminal"
source "$SOURCE_DIR/scripts/env.sh"
BUILD_DIR="${BUILD_DIR:-$(terminal_resolve_build_dir "$SOURCE_DIR")}"
exec python3 "$SOURCE_DIR/tools/desktop_demo.py" --build "$BUILD_DIR" "$@"
