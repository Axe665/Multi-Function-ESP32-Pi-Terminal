# 稳定性冒烟（10 min，2026-11-10）

## 1. 脚本改进

`tools/perf/hypervisor_stability.sh` 新增 `ORPI_STABILITY_SECONDS`：
可直接指定总时长（冒烟用），缺省仍按小时换算。

```sh
ORPI_STABILITY_SECONDS=600 ORPI_STABILITY_OUT=/tmp/stability-smoke.csv \
  tools/perf/hypervisor_stability.sh 0 30 <pid>
```

## 2. 实测

- 目标：系统级 `hypervisord`（pid 52162，`--require-hello-sig`，state `/var/lib/orpi-hypervisor`）；
- 采样：30 s × 20 次（10 min），共 21 行 CSV；
- 结果：`first=18368KB last=17960KB growth=-2%` → **PASS**（阈值 5%）；
- 常驻内存约 **18 MB**，远低于 §11.2 的 120 MB 预算（空闲态；负载态另测）。

```text
ts,rss_kb,threads
... 21 行 ...
first=18368KB last=17960KB growth=-2% (阈值 5%)
```

## 3. 说明与残余

- 10 min 只验证"脚本可用 + 空闲无增长"，**不等于 72 h**；
- 72 h 需在目标机（Pi 3B / A64 / Rock64）跑：
  ```sh
  ORPI_STABILITY_OUT=/var/log/orpi-stability.csv \
    tools/perf/hypervisor_stability.sh 72 300
  ```
- 负载态（10 用户轮换 + 模块 + WebEngine）需另跑一轮，用 headless 与带屏两种配置；
- 系统级 outbox 当前为空，`quality_check.py` 对空文件返回 1（0 到达率），
  真实批次需在设备产生数据后检查。
