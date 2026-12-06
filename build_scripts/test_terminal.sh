#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SOURCE_DIR="$ROOT/pi_terminal"
source "$SOURCE_DIR/scripts/env.sh"
BUILD_DIR="${BUILD_DIR:-$(terminal_resolve_build_dir "$SOURCE_DIR")}"
export BUILD_DIR
bash "$ROOT/build_scripts/build_terminal.sh" "$@"
ctest --test-dir "$BUILD_DIR" --output-on-failure --output-junit "$BUILD_DIR/test-results.xml"
