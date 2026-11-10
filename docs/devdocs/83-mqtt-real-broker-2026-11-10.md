# 真实 MQTT broker 联调（2026-11-10）

## 1. 环境

- Ubuntu 24.04，`mosquitto 2.0.18`（apt）；
- 自签 CA + server 证书（SAN `localhost`/`127.0.0.1`）+ client 证书；
- listener `127.0.0.1:8883`，`require_certificate true`（mTLS），
  测试期 `allow_anonymous true`（证书仍强制；生产应关匿名）。

## 2. 验证

| 用例 | 结果 |
|---|---|
| `mosquitto_pub` 带客户端证书 | ✅ 发布成功 |
| `mosquitto_pub` 不带证书 | ✅ 被拒（TLS 握手失败） |
| `MqttClient`（TLS1.3 + mTLS）CONNECT→CONNACK | ✅ `ready` 信号 54 ms 内到达 |
| `MqttClient` PUBLISH QoS1 → PUBACK | ✅ `published(packetId)` 收到 |

测试用例 `mqtt_broker_integration`：

```sh
ORPI_MQTT_TEST=1 \
ORPI_MQTT_CA=/tmp/mqtt-tls/ca.crt \
ORPI_MQTT_CERT=/tmp/mqtt-tls/client.crt \
ORPI_MQTT_KEY=/tmp/mqtt-tls/client.key \
  .orpi-test-build/mqtt_broker_integration_test
```

默认（无 `ORPI_MQTT_TEST`）`QSKIP`，不阻塞常规 CTest。

## 3. 清理

测试后删除 `/etc/mosquitto/conf.d/orpi-test.conf` 并重启 mosquitto（8883 关闭），
避免测试监听残留；证书留在 `/tmp/mqtt-tls` 供复测。

## 4. daemon 级联调（outbox → MQTT → PUBACK → markSent）

临时 daemon：

```sh
hypervisord --socket /tmp/hv-mqtt2.sock --state-dir /tmp/hv-mqtt-state \
  --outbox /tmp/hv-mqtt-outbox.jsonl \
  --mqtt-host 127.0.0.1 --mqtt-port 8883 --mqtt-topic orpi/ingest \
  --mqtt-ca /tmp/mqtt-tls/ca.crt --mqtt-cert /tmp/mqtt-tls/client.crt \
  --mqtt-key /tmp/mqtt-tls/client.key
```

5 个 subject × 3 条记录 → `agg=15`、outbox 2 批 → 多次 `report.now` tick 后：

```json
{"outbox_pending":0,"outbox_sent":2,"outbox_failed":0,"agg":15}
```

daemon 日志：`hypervisor outbox mqtt: ready`。

**过程中修掉一个真实 bug**：`OutboxSender::setConfig` 只保存了 mqtt 字段，
没有把配置传给内部 `MqttClient`，导致 `mqtt broker not configured`。
现已在 `setConfig` 中构造 `MqttClient::Config` 并下发。

## 5. 残余

- 生产 broker 需要 `allow_anonymous false` + ACL/PSK 策略，测试配置不进入产品；
- QoS1 的 PUBACK 丢失重发靠 outbox 行未 `markSent` + 下一轮 tick，未做客户端内重发计时器。
