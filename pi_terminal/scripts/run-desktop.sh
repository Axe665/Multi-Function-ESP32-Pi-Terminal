#!/usr/bin/env bash
set -euo pipefail
SOURCE_DIR="$(dirname "$(dirname "$(realpath "${BASH_SOURCE[0]}")")")"
source "$SOURCE_DIR/scripts/env.sh"
BUILD_DIR="${BUILD_DIR:-$(terminal_resolve_build_dir "$SOURCE_DIR")}"
exec python3 "$SOURCE_DIR/tools/desktop_demo.py" --build "$BUILD_DIR" "$@"
