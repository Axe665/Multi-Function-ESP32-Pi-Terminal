#!/usr/bin/env python3
"""方案 §11.4 数据质量：检查 outbox 里的 telemetry 批次。

用法：quality_check.py <outbox.jsonl> [--min-batches N]
检查：
  - k 分布：k>=5 的桶占比（目标 >=90%）
  - 原始字段拦截：aggregate 里出现 userId/subject/min/max 即失败
  - advice 项是否带 quality/source（低置信度标注）
退出码：0 通过，1 有违规，2 参数/文件错误。
"""
import json
import sys

FORBIDDEN_AGG_KEYS = {"user_id", "userId", "subject", "min", "max", "values"}
FORBIDDEN_ROOT_KEYS = {"user_id", "userId", "user_name"}


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__, file=sys.stderr)
        return 2
    path = sys.argv[1]
    try:
        text = open(path, "r", encoding="utf-8").read()
    except OSError as exc:
        print(f"读取失败：{exc}", file=sys.stderr)
        return 2
    # 同时支持 JSONL（真实 outbox）与单个缩进 JSON（契约示例）。
    lines = [line for line in text.splitlines() if line.strip()]
    if not lines:
        print("没有批次：0 到达率", file=sys.stderr)
        return 1

    batches = 0
    buckets = 0
    k_ok = 0
    violations = []
    batches_input = lines
    try:
        json.loads(text)
        batches_input = [text]
    except json.JSONDecodeError:
        pass
    for index, line in enumerate(batches_input, 1):
        try:
            batch = json.loads(line)
        except json.JSONDecodeError as exc:
            violations.append(f"第 {index} 行不是合法 JSON：{exc}")
            continue
        batches += 1
        for key in FORBIDDEN_ROOT_KEYS:
            if key in batch:
                violations.append(f"第 {index} 行根出现 {key}")
        for aggregate in batch.get("aggregates", []):
            buckets += 1
            if aggregate.get("k", 0) >= 5:
                k_ok += 1
            for key in FORBIDDEN_AGG_KEYS:
                if key in aggregate:
                    violations.append(f"第 {index} 行 aggregate 出现 {key}")
        for item in batch.get("advice", []):
            if "source" not in item or "quality" not in item:
                violations.append(f"第 {index} 行 advice 缺 source/quality")

    ratio = (k_ok / buckets) if buckets else 0.0
    print(f"批次={batches} 桶={buckets} k>=5 占比={ratio:.1%}")
    if ratio < 0.9:
        violations.append(f"k>=5 占比 {ratio:.1%} < 90%")
    if violations:
        for item in violations[:20]:
            print(f"FAIL: {item}", file=sys.stderr)
        return 1
    print("PASS: 数据质量检查通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
