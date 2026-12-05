# 补强三项：HV 内存口径 / 双网切换自动化 / trend-mlp 训练规格（2026-11-11）

v2.3 全量对照之后，还有三处「功能位在、证据不在」的地方。本轮不新增业务功能，
只把三件事的证据补上：前两件是测试，第三件是把等产物的那项写成可执行规格。

| # | 问题 | 本轮结果 |
|---|---|---|
| 1 | §11.2「HV 常驻内存 <120 MB」量的是测试进程内引擎的 RSS 增量（1.25 MB） | 改为启动真实 `mt-hypervisor` 读 `/proc/<pid>/status`：**37 MB** |
| 2 | §11.1「双网切换 30 s 内切有线」只有脚本，没有自动化测试 | 新增 `wifi_failover`：10 个场景，PATH 注入假 `nmcli/ping/ip/logger` |
| 3 | §4.3「判断由规则 + ONNX 负责」走的是自研 INT8，不是 ONNX | 写出 `117-trend-mlp-training-2026-11-11.md`（产物规格，等训练） |

`ctest`：**98/98 通过**（原 97 + `wifi_failover`）。

## 1. HV 常驻内存：改成 daemon 口径

方案 §11.2 管的是「HyperVisor 常驻内存」，也就是 **`mt-hypervisor` 进程的 RSS**。
原实现测的是测试进程内 `HypervisorEngine` 初始化前后的差，口径错了三层：

- 漏掉 daemon 自己的开销：Qt 事件循环、Unix socket server、信号/定时器、analytics.db 句柄；
- 漏掉 `--state-dir` 触发的身份初始化（device-salt、模型层加载）；
- 被 QtTest 自身内存污染——测试进程基线里已经含着大量已释放但未归还的页。

新实现（`tests/performance_budget_test.cpp::hypervisorResidentMemory`）：

```text
QProcess 启动 mt-hypervisor
  --socket <tmp>/hv.sock --rules config/hypervisor-rules.default.json
  --state-dir <tmp>/state --modules-dir <tmp>/modules
等 socket 出现 → hello 绑定会话 → 500 条 record（聚合/规则/outbox 跑到稳态）
读 /proc/<pid>/status 的 VmRSS 与 VmHWM → 断言 < 120 MB → terminate
```

实测（开发机，已装 19 MB `shared_student_int8.orpi`，daemon 日志确认 `model layer ready`）：

| 项 | 值 |
|---|---|
| daemon RSS | **37 632 KiB（36.8 MB）** |
| daemon VmHWM | 37 632 KiB |
| headless RSS（同一轮） | 25 952 KiB |

之所以能起真进程：`mt-hypervisor` 不带 `--systemd-socket` 时接受 `--socket <path>`，
不依赖 systemd 的 fd 3。CMake 为此给测试加了 `HYPERVISORD_PATH` 与
`HYPERVISOR_RULES_FILE` 两个编译期路径，并 `add_dependencies(... hypervisord)`。

> 口径仍是「不含模型子进程」：§11.2 的 120 MB 与「模型子进程另计 ≤200 MB」是两条线，
> 本轮只证明了前者。

## 2. 双网切换：不需要真 NetworkManager 也能测

`orpi-wifi-failover.sh` 的依赖全在 PATH 上（`nmcli`、`ip`、`ping`、`logger`），所以
测试用**假命令**覆盖全部分支，不碰真实网络。新增 `tests/wifi_failover_test.py`：

| 场景 | 断言 |
|---|---|
| 没有 WiFi 接口 | 不动、不写计数（避免把「纯有线」误判成掉线） |
| 有线已激活 | 清空计数、不重复 `connection up` |
| WiFi 掉线 | 立即 `connection up <eth>`，且不做 ICMP 探测 |
| 探测通达 | 清空计数、不切换；探测目标是默认网关、走 `-I wlan0` |
| 没有默认路由 | 探测退回 `1.1.1.1` |
| 连续 3 次探测失败 | 第 1/2 次只累计（1、2），第 3 次才切；切换成功清计数 |
| `connection up` 失败 | 保留计数（3），下轮继续重试而不是回到 0 |
| MQTT keepalive 丢包标记 | 不等探测立即切，并消费掉标记 |
| 没有有线连接配置 | 不动（切不了也不去动 WiFi） |
| 宿主机没有 `nmcli` | 直接退出 0 |

另外校验 §11.1 的 30 s 预算本身：`orpi-wifi-failover.timer` 的 `OnUnitActiveSec=5s`
× `ORPI_FAILOVER_FAILS=3` = **15 s < 30 s**，最坏检测时间留了一倍余量。

脚本为此做了一处**不改变生产行为**的改动：MQTT 丢包标记路径从硬编码
`/run/orpi-wifi-failover/mqtt-miss` 改为 `MQTT_MISS="${ORPI_FAILOVER_MQTT_MISS:-/run/orpi-wifi-failover/mqtt-miss}"`，
默认值与 `MqttClient.cpp` 写入的路径完全相同，只为测试能指到临时目录。同时修掉了
文件头注释里把该标记写成 `${STATE}-mqtt` 的错误描述。

**测试有效性**：把 override 改回硬编码后，`scenario_mqtt_miss` 立刻失败（已验证），
说明断言不是空转。

## 3. trend-mlp：先写规格，再等产物

§4.3 的「判断」目前由 `SharedStudentAdvisor`（21 维 `dimensionless_v1` + 自研 INT8
`.orpi`）承担，功能位（risk/confidence）是通的，但技术路线不是 ONNX。这一项没法在端内
补完——它等的是训练产物。所以本轮交付的是**训练规格**：
`117-trend-mlp-training-2026-11-11.md`。

规格里定死的部分（不改就无法接线）：

- 产物：`trend-mlp.onnx` ≤ 2 MB、opset 17、`x_stat[1,24,7]` + `x_mask[1,24]` →
  `risk_logits[1,3]` + `trend_score[1,1]`；
- 输入：24 个 15 min 窗口（覆盖 6 h），逐窗 7 维，变换与
  `SharedStudentAdvisor::appendDimensionless` 逐行一致；
- 输出：`risk_logits` 顺序 `info/watch/alert`（未 softmax），`trend_score ∈ [0,1]` 是
  **强度**——无量纲特征里没有「高是坏还是低是坏」，方向只能由规则表给；
- 标签：`trend_z = (未来 6 h 均值 - 近 7 天同时段基线) / baseline_std`，
  `trend_score = clamp(|trend_z|/3, 0, 1)`，risk 阈值 1.5 / 3.0；
- 运行方式：`mt-hypervisor-model` 子进程（§4.1 定的是 Python 3.12）+ onnxruntime CPU，
  子进程 RSS ≤ 60 MB，p95 < 50 ms，缺文件/崩溃/超时回规则路径；
  **Python + onnxruntime 的空载 RSS 大概率超 60 MB**，这条已写进规格的风险提示与未决项。

运行时侧（onnxruntime 链接、子进程、协议）还没写，等产物形状定稿后按规格 §2 实现；
`health.trend_model` 继续报 `available=false` 是当前正确状态，不是回归。

## 4. 验证

```bash
source pi_terminal/scripts/env.sh
ctest --test-dir <build> -j$(nproc)          # 98/98
ctest --test-dir <build> -R "performance_budget|wifi_failover" --output-on-failure
```

`performance_budget` 的 stdout 里现在有两行可直接抄进验收报告的数字：

```text
QINFO : hypervisor daemon rss (KiB): 37632 peak: 37632
QINFO : headless rss (KiB): 25952
```

> 其中「运行时侧还没写」与「`health.trend_model` 继续报 `available=false`」已被 `TrendModelClient` 的实现取代（字段已改为 `configured`/`ready`/`error`）；`trend-mlp.onnx` 产物仍未交付（2026-12-06 复核）。
