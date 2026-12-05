#!/usr/bin/env python3
"""HyperVisor advice model training template.

This is a template, not part of the terminal build and not a medical device.
It trains a per-metric 3-class risk model (info/watch/alert) from JSONL
features exported by the HyperVisor feature pipeline.

Input JSONL record:
  {"metric": "measurement.blood_pressure.systolic",
   "features": [21 numbers in FEATURE_NAMES order],
   "label": 0|1|2,
   "label_source": "rule|human",
   "sample_id": "..."}

Requires PyTorch and onnx (install manually in a training environment):
  python3 -m pip install torch onnx onnxruntime
"""
from __future__ import annotations

import argparse
import json
import math
import sys
from pathlib import Path

FEATURE_NAMES = [
    "5m.n", "5m.mean", "5m.slope", "5m.z", "5m.min", "5m.max", "5m.last",
    "1h.n", "1h.mean", "1h.slope", "1h.z", "1h.min", "1h.max", "1h.last",
    "24h.n", "24h.mean", "24h.slope", "24h.z", "24h.min", "24h.max", "24h.last",
]
CLASSES = ["info", "watch", "alert"]


def load_jsonl(path: Path) -> list[dict]:
    rows: list[dict] = []
    with path.open("r", encoding="utf-8") as handle:
        for line_no, line in enumerate(handle, 1):
            line = line.strip()
            if not line:
                continue
            try:
                row = json.loads(line)
            except json.JSONDecodeError as error:
                raise SystemExit(f"{path}:{line_no}: {error}") from error
            features = row.get("features")
            if not isinstance(features, list) or len(features) != len(FEATURE_NAMES):
                raise SystemExit(f"{path}:{line_no}: features must have {len(FEATURE_NAMES)} values")
            row["features"] = [float(value) for value in features]
            if not all(math.isfinite(value) for value in row["features"]):
                raise SystemExit(f"{path}:{line_no}: non-finite feature")
            label = int(row.get("label", -1))
            if label not in (0, 1, 2):
                raise SystemExit(f"{path}:{line_no}: label must be 0/1/2")
            row["label"] = label
            rows.append(row)
    if not rows:
        raise SystemExit(f"{path}: no samples")
    return rows


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", required=True, type=Path, help="training JSONL")
    parser.add_argument("--val-data", type=Path, help="optional validation JSONL")
    parser.add_argument("--out", required=True, type=Path, help="output directory")
    parser.add_argument("--metric", default="measurement.blood_pressure.systolic")
    parser.add_argument("--epochs", type=int, default=40)
    parser.add_argument("--batch-size", type=int, default=64)
    parser.add_argument("--learning-rate", type=float, default=1e-3)
    parser.add_argument("--seed", type=int, default=7)
    parser.add_argument("--version", default="1.0.0")
    parser.add_argument("--device", default="cpu", help="cpu or cuda (ROCm uses cuda device)")
    args = parser.parse_args()

    try:
        import torch
        from torch import nn
        from torch.utils.data import DataLoader, TensorDataset
    except ImportError:
        print("PyTorch is required for this template: python3 -m pip install torch onnx onnxruntime",
              file=sys.stderr)
        return 2

    torch.manual_seed(args.seed)
    device = torch.device(args.device)
    if device.type == "cuda" and not torch.cuda.is_available():
        print("CUDA/ROCm device requested but not available", file=sys.stderr)
        return 2
    print(f"device={device} torch={torch.__version__} hip={getattr(torch.version, 'hip', None)}")
    train_rows = [row for row in load_jsonl(args.data)
                  if row.get("metric", args.metric) == args.metric]
    val_rows = ([row for row in load_jsonl(args.val_data)
                 if row.get("metric", args.metric) == args.metric]
                if args.val_data else train_rows[int(len(train_rows) * 0.85):])
    if not train_rows:
        raise SystemExit(f"no samples for metric {args.metric}")
    train_rows = train_rows[:max(1, int(len(train_rows) * 0.85))] if not args.val_data else train_rows

    # 归一化只使用训练集；推理端必须按 metadata 里的 mean/std 做同样变换。
    count = len(train_rows)
    mean = [sum(row["features"][i] for row in train_rows) / count for i in range(len(FEATURE_NAMES))]
    variance = [sum((row["features"][i] - mean[i]) ** 2 for row in train_rows) / count
                for i in range(len(FEATURE_NAMES))]
    std = [math.sqrt(value) if value > 1e-12 else 1.0 for value in variance]

    def tensor(rows: list[dict]):
        xs = [[(row["features"][i] - mean[i]) / std[i] for i in range(len(FEATURE_NAMES))]
              for row in rows]
        ys = [row["label"] for row in rows]
        return torch.tensor(xs, dtype=torch.float32), torch.tensor(ys, dtype=torch.long)

    x_train, y_train = tensor(train_rows)
    x_val, y_val = tensor(val_rows)

    counts = torch.bincount(y_train, minlength=3).float()
    weights = (counts.sum() / (counts + 1e-6)).clamp(max=20.0)
    model = nn.Sequential(
        nn.Linear(len(FEATURE_NAMES), 64), nn.ReLU(), nn.Dropout(0.10),
        nn.Linear(64, 32), nn.ReLU(), nn.Linear(32, 3),
    )
    optimizer = torch.optim.AdamW(model.parameters(), lr=args.learning_rate, weight_decay=1e-4)
    loss_fn = nn.CrossEntropyLoss(weight=weights)
    loader = DataLoader(TensorDataset(x_train, y_train), batch_size=args.batch_size, shuffle=True)
    model.to(device)

    model.train()
    for epoch in range(1, args.epochs + 1):
        total = 0.0
        for xb, yb in loader:
            xb = xb.to(device)
            yb = yb.to(device)
            optimizer.zero_grad()
            loss = loss_fn(model(xb), yb)
            loss.backward()
            optimizer.step()
            total += float(loss.item()) * len(xb)
        if epoch == 1 or epoch % 10 == 0:
            print(f"epoch {epoch:3d} loss={total / len(train_rows):.4f}")

    model.eval()
    with torch.no_grad():
        logits = model(x_val.to(device))
        pred = logits.argmax(dim=1)
        accuracy = float((pred == y_val).float().mean().item()) if len(y_val) else 0.0
        print(f"validation accuracy={accuracy:.4f} samples={len(y_val)}")
        if len(y_val):
            for index, name in enumerate(CLASSES):
                mask = y_val == index
                if int(mask.sum()):
                    recall = float((pred[mask] == index).float().mean().item())
                    print(f"  recall {name}: {recall:.4f} (n={int(mask.sum())})")

    model.cpu().eval()
    args.out.mkdir(parents=True, exist_ok=True)
    onnx_path = args.out / "model.onnx"
    dummy = torch.zeros(1, len(FEATURE_NAMES), dtype=torch.float32)
    torch.onnx.export(
        model, dummy, str(onnx_path),
        input_names=["features"], output_names=["risk_logits"],
        dynamic_axes={"features": {0: "batch"}, "risk_logits": {0: "batch"}},
        opset_version=17, do_constant_folding=True,
    )

    metadata = {
        "schema": "orpi.hv.model.v1",
        "metric": args.metric,
        "version": args.version,
        "opset": 17,
        "input": "features",
        "output": "risk_logits",
        "feature_order": FEATURE_NAMES,
        "classes": CLASSES,
        "normalization": {"mean": mean, "std": std},
        "training": {"samples": len(train_rows), "epochs": args.epochs, "seed": args.seed},
        "safety": "rule-distilled/demo model; not a medical device",
    }
    (args.out / "model.json").write_text(json.dumps(metadata, ensure_ascii=False, indent=2) + "\n",
                                         encoding="utf-8")
    print(f"wrote {onnx_path} and {args.out / 'model.json'}")
    print("ONNX is not loaded by hypervisord yet; implement IAdviceModel in the next iteration.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
