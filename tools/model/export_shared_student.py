#!/usr/bin/env python3
"""把 shared_student_int8.onnx 导出成端侧 C++ 可直接加载的 INT8 MLP。

格式（小端）:
  magic   b"ORPIMLP1"
  u32     layer_count
  per layer:
    u32 rows, u32 cols          # weight [rows, cols] = [out, in]
    u8  has_relu
    f32 weight_scale
    i32 weight_zero_point
    i8  weights[rows*cols]      # 行主序
    f32 bias[rows]

同时输出 reference.json：固定输入下的 ONNX Runtime logits/softmax，供 C++ 单测逐值对比。
"""
import argparse
import json
import struct
from pathlib import Path

import numpy as np
import onnx
import onnxruntime as ort


def load_initializer(model, name):
    for init in model.graph.initializer:
        if init.name == name:
            return onnx.numpy_helper.to_array(init)
    raise KeyError(name)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--onnx", type=Path, required=True)
    parser.add_argument("--meta", type=Path, required=True, help="shared_student.json")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--reference", type=Path, required=True)
    args = parser.parse_args()

    model = onnx.load(str(args.onnx))
    meta = json.loads(args.meta.read_text(encoding="utf-8"))

    # 三个 MatMulInteger 权重（INT8 模型里的名字是 <idx>.weight_quantized）。
    layers = []
    for idx, relu in (("0", True), ("3", True), ("5", False)):
        w = load_initializer(model, f"{idx}.weight_quantized")
        scale = float(load_initializer(model, f"{idx}.weight_scale"))
        zp = int(load_initializer(model, f"{idx}.weight_zero_point"))
        bias = load_initializer(model, f"{idx}.bias")
        assert w.dtype == np.int8, w.dtype
        # ONNX 里 MatMul 的 weight 是 [in, out]；C++ 按行主序 [out, in] 乘，统一转置。
        w = w.T
        layers.append((w, scale, zp, bias, relu))

    with args.out.open("wb") as fh:
        fh.write(b"ORPIMLP1")
        fh.write(struct.pack("<I", len(layers)))
        for w, scale, zp, bias, relu in layers:
            rows, cols = w.shape
            fh.write(struct.pack("<II", rows, cols))
            fh.write(struct.pack("<B", 1 if relu else 0))
            fh.write(struct.pack("<f", scale))
            fh.write(struct.pack("<i", zp))
            fh.write(np.ascontiguousarray(w, dtype=np.int8).tobytes())
            fh.write(np.ascontiguousarray(bias, dtype="<f4").tobytes())

    # 参考推理：用固定输入跑 ONNX Runtime。
    rng = np.random.default_rng(20261111)
    features = rng.normal(0.0, 1.0, size=(1, 21)).astype(np.float32)
    session = ort.InferenceSession(str(args.onnx), providers=["CPUExecutionProvider"])
    logits = session.run(["risk_logits"], {"features": features})[0]
    logits = logits.reshape(-1).astype(np.float64)
    exp = np.exp(logits - logits.max())
    softmax = exp / exp.sum()
    args.reference.write_text(json.dumps({
        "schema": "orpi.hv.shared-student-reference.v1",
        "feature_order": meta["feature_order"],
        "features": features.reshape(-1).tolist(),
        "logits": logits.tolist(),
        "softmax": softmax.tolist(),
        "classes": meta["classes"],
        "normalization": meta["normalization"],
    }, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"wrote {args.out} ({args.out.stat().st_size} bytes), {args.reference}")


if __name__ == "__main__":
    main()
