#!/usr/bin/env python3
"""Train one HyperVisor advice model per metric from a mixed JSONL file.

This is a thin wrapper around train_advice_model.py.  The single-metric
script remains the pedagogical implementation; this wrapper exists because
HyperVisor covers environment, planter, fence and blood-pressure metrics,
not just blood pressure.

Example:
  python3 tools/train_advice_models.py \
    --data training/test-data/sample-features.jsonl --out release/models
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent


def metrics_in(path: Path) -> list[str]:
    metrics = set()
    with path.open("r", encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if line:
                metrics.add(json.loads(line).get("metric", ""))
    return sorted(metric for metric in metrics if metric)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", required=True, type=Path)
    parser.add_argument("--val-data", type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--metric", action="append", default=[],
                        help="metric to train (repeatable); default: all metrics in data")
    parser.add_argument("--epochs", type=int, default=40)
    parser.add_argument("--batch-size", type=int, default=64)
    parser.add_argument("--seed", type=int, default=7)
    parser.add_argument("--device", default="cpu")
    args = parser.parse_args()

    available = metrics_in(args.data)
    selected = args.metric or available
    missing = [metric for metric in selected if metric not in available]
    if missing:
        print(f"metrics not found in data: {', '.join(missing)}", file=sys.stderr)
        return 2
    if not selected:
        print("no metrics in data", file=sys.stderr)
        return 2

    args.out.mkdir(parents=True, exist_ok=True)
    for index, metric in enumerate(selected):
        safe = metric.replace(".", "_")
        target = args.out / safe
        command = [sys.executable, str(ROOT / "train_advice_model.py"),
                   "--data", str(args.data), "--out", str(target),
                   "--metric", metric, "--epochs", str(args.epochs),
                   "--batch-size", str(args.batch_size), "--seed", str(args.seed + index),
                   "--device", args.device]
        if args.val_data:
            command += ["--val-data", str(args.val_data)]
        print(f"[{index + 1}/{len(selected)}] {metric} -> {target}")
        completed = subprocess.run(command)
        if completed.returncode != 0:
            return completed.returncode
    print(f"trained {len(selected)} metric model(s) under {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
