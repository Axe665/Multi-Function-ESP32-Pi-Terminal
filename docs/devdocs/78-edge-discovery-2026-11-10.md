# §4.7 mDNS 边发现（2026-11-10）

## 1. 实现

`EdgeDiscovery`（core）：

- 调用 `avahi-browse -rpt _orpi-edge._tcp`：
  - `-r` 解析地址/端口/TXT，`-p` 可解析输出，`-t` 结束即退出；
  - 5 s 超时强制结束，避免发现页卡住；
- 解析 `=` 行：`=;iface;proto;name;type;domain;host;address;port;"txt";flags`，
  TXT 按逗号拆 `k=v`；缺地址/端口的行忽略；
- **CA 指纹信任根**：`ORANGE_PI_EDGE_CA_FINGERPRINT`（sha256 hex，可带冒号），
  规范化（去冒号/空白、小写）后比较；
  - 不匹配的边计入 `rejected`，不进入 `edges` 列表（假边被拒）；
  - 信任根为空时不信任任何边；
- 暴露 `available / scanning / edges / rejected` 与 `start()/stop()`。

QML：设置 → 网络连接管理 → “发现边”分组：扫描按钮、状态文案、可信边列表
（名称 · 地址:端口）。

## 2. 边界

- mDNS 只负责发现，**不替代 NetworkGate**；发现后是否出端仍由
  `NetworkGate::Purpose::Advice` 与 `PrivacySettings::l1OutEnabled` 决定；
- 连接仍走 mTLS：`L1OutClient` / `OutboxSender` 的 CA/证书/私钥由部署环境注入，
  发现的 `ca` 只用于信任根比对，不自动写入信任库；
- 发现结果不落盘（不写 QSettings），避免"曾经见过的假边"被持久信任。

## 3. 验证

```sh
edge_discovery_test      # 6/6：解析、畸形行、指纹规范化、可用性
ui_responsive_touch      # 1024×600，发现分组不影响布局
```

## 4. 残余

- 端侧没有"配对/证书签发"流程（属边侧配对码 + mTLS 批次）；
- `avahi-browse` 依赖 `avahi-utils`；未安装时 `available=false`，UI 只提示不可用；
- 发现结果到 endpoint 的自动填充未做（避免把未配对边直接设为出端目标）。
