#!/usr/bin/env python3
"""Command entry for the standalone acceptance toolchain."""
from __future__ import annotations

import sys

if sys.version_info < (3, 11):
    raise SystemExit("需要 Python 3.11+（tomllib）")

from orpi_acceptance.cli import main

if __name__ == "__main__":
    raise SystemExit(main())
