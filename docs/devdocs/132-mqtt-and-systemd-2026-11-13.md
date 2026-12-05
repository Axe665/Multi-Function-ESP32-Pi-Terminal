# MQTT TLS 与守护进程 systemd 化（2026-11-13 夜）

## 一、`tlsv1 alert decrypt error`：根因是边侧 CRL 签名失效

### 排查过程

| 检查 | 结果 |
|---|---|
| Pi → broker 的 DNS | `mqtt.edge.local` → `192.168.77.2`（broker 就在开发机） |
| `openssl s_client -tls1_3`（Pi 侧） | 客户端视角 CONNECTION ESTABLISHED |
| broker 日志（`/tmp/mosquitto-edge.log`） | `OpenSSL Error[0]: asn1 encoding routines::EVP lib`、`certificate verify failed` |
| 证书本身 | 有效期到 2027、issuer 与 broker `cafile` 一致、`openssl verify` 通过 |
| `mosquitto_pub` 用同一证书 | 同样失败，broker 报同一错误 |
| `openssl verify -CRLfile crl.pem -crl_check` | **`error 8: CRL signature failure` + `ASN1_item_verify_ctx:EVP lib`** |

结论：**边 CA 被重新生成过，而 `docker/mosquitto/certs/crl.pem` 还是旧 CA 私钥签的**。
broker 配了 `crlfile`，每次校验客户端证书时连 CRL 一起验签 → 失败 → 发 `decrypt_error` alert。
TLS 版本、证书链、私钥匹配都没有问题。

### 修复

用**当前** CA（`data/ca/edge-ca.crt` + `edge-ca.key`）重签 CRL，保留原有 4 个吊销条目：

```python
# 从旧 CRL 读出条目，用新 CA 重新签名（cryptography）
old = x509.load_pem_x509_crl(open('/tmp/crl.pem.bak','rb').read())
builder = (x509.CertificateRevocationListBuilder()
           .issuer_name(ca_crt.subject).last_update(now)
           .next_update(now + dt.timedelta(days=7)))
for rev in old:
    builder = builder.add_revoked_certificate(
        x509.RevokedCertificateBuilder().serial_number(rev.serial_number)
        .revocation_date(rev.revocation_date).build())
crl = builder.sign(ca_key, hashes.SHA256())
```

验证：`openssl verify -CRLfile crl.pem -crl_check` → OK；`mosquitto_pub` 连上并 PUBACK；
Pi 的 daemon health 里 `outbox_mqtt.ready=true, subscribed=true, last_error=""`。

> 边仓注意：`make_broker_cert.py` 依赖 `edge/security.crl_pem()`，而它要开 SQLCipher 库
> （缺 `sqlcipher3` 驱动时报 `file is not a database`）。开发机没装驱动时，本轮改用
> cryptography 直接重签。长期应修 `crl_pem()` 的降级路径或在部署机装驱动。

### 端侧顺带改动

`MqttClient` / `HypervisorOutboxSender` / `L1OutClient` 的 TLS 从强制 `TlsV1_3`
改为 `TlsV1_2OrLater`（仍优先 1.3）。本轮根因不在版本，但这让端在只支持 1.2 的
broker 上也能连（提交 `90290e8`）。

## 二、daemon 改用户级 systemd（不再手工 nohup）

### 单元（Pi 上 `~/.config/systemd/user/mt-hypervisor.service`）

```ini
[Unit]
Description=HyperVisor (end side, /opt layout)
After=network-online.target

[Service]
Type=simple
Environment=LD_LIBRARY_PATH=/opt/orange-pi-terminal/qt/lib:/opt/orange-pi-terminal/lib/orange-pi-terminal
Environment=ORPI_HV_MODELS_DIR=/opt/orange-pi-terminal/share/orange-pi-terminal/models/shared_student
Environment=ORPI_ADVICE_TEXT_BIN=/opt/orange-pi-terminal/libexec/orange-pi-terminal/advice-270m
Environment=ORPI_ADVICE_TEXT_DIR=/opt/orange-pi-terminal/share/orange-pi-terminal/models/advice-270m
Environment=ORPI_TREND_MODEL_BIN=/opt/orange-pi-terminal/libexec/orange-pi-terminal/trend-mlp
RuntimeDirectory=mt-hypervisor
RuntimeDirectoryMode=0700
ExecStart=/opt/orange-pi-terminal/libexec/orange-pi-terminal/mt-hypervisor \
  --socket %t/mt-hypervisor/hypervisor.sock \
  --device-id mt-3b-01 --edge-id edge-lab-01 \
  --mqtt-host mqtt.edge.local --mqtt-port 18883 \
  --mqtt-ca /home/raspberrypi/edge-ca.crt \
  --mqtt-cert <pi>/edge-device.crt --mqtt-key <pi>/edge-device.key \
  --state-dir /home/raspberrypi/.local/share/orpi-hypervisor \
  --modules-dir /opt/orange-pi-terminal/lib/orange-pi-terminal/modules
Restart=on-failure
RestartSec=3

[Install]
WantedBy=default.target
```

要点：

- **用户级**（raspberrypi）运行：socket 属主自然正确，`peerIsCurrentUser` 通过；
  不需要再手工 `chown`；
- `RuntimeDirectory` 自己建 `/run/user/1000/mt-hypervisor`；
- 模型/后端路径显式给环境变量（/opt 布局下默认探测的是 /usr）；
- `loginctl enable-linger raspberrypi` 已开，重启后不依赖图形登录即可拉起。

### 验证

- `systemctl --user is-active/enabled mt-hypervisor` → active / enabled；
- 终端 `hypervisor client: connected`；
- `health.outbox_mqtt.ready = true`；
- `systemctl --user restart mt-hypervisor` 后终端 1 s 内自动重连。

## 三、仍待办

1. 边仓 `crl_pem()` 在无 sqlcipher 驱动时的降级（否则重签 CRL 得手工做）；
2. 终端的 `pi-module-terminal.service` 仍是最后一段手工 drop-in 拼的，建议把
   `40-hypervisor.conf` 的内容并进正式安装脚本；
3. 文案模型在 Pi 3B 上的算力上限（见 devdocs 131）未变。

## 四、补记：`bad hello signature` 与状态目录不一致

部署 systemd 单元后，客户端点「提建议」仍然失败，日志是：

```
hypervisor client: hello failed NOT_AUTHORIZED bad hello signature
```

### 根因

daemon 的 `--state-dir` 是 `~/.local/share/orpi-hypervisor`（沿用旧手工部署的路径），
而客户端 `DeviceIdentity::defaultStateDir()` 按 XDG 规范取
`~/.local/state/orange-pi-terminal`。两边各自 `loadOrCreate` 出了**不同的 device-salt**，
于是派生出不同的 device-key，`hello` 的 HMAC 签名对不上 → `helloDone_` 永远 false
→ 点「提建议」报 `not connected`。

> 客户端注释里其实写了这条约束（"用户级 daemon 用的是自己的 state-dir key；
> 此时读系统 key 会签错"），但部署时没意识到 `--state-dir` 和默认目录不是同一处。

### 修复

1. 把旧的 `device-salt` / `device-key` 复制到 `~/.local/state/orange-pi-terminal`
   （**salt 必须沿用**，否则假名与聚合库密钥全部变化）；
2. systemd 单元去掉 `--state-dir`，改用默认目录；
3. 重启后 `analytics.db` 因密钥变化被重命名为 `.corrupt-<ts>` 并重建（历史聚合丢失，
   用户库不受影响）。

### 验证

用当前 `device-key` 手工签一个 `hello{session,uid,exp,sig}` 发给 daemon：

```
signed hello ok: True
```

说明两端密钥已一致。客户端重启后重新加载 key，登录即可正常 `hello`。

### 部署约束（写进 checklist）

`mt-hypervisor --state-dir X` 与终端侧 `ORANGE_PI_HV_STATE_DIR`（或默认 XDG 目录）
必须指向同一处；否则表现为**能连上但 hello 一直失败**，UI 只会显示 `not connected`。
