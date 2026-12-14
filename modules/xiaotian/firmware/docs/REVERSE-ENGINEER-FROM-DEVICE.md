# 从设备读回最新固件并校准本工程

设备上那版固件是**唯一真相来源**：仓库里 2026-11-18 的 v2.1.0 不是最新版，
迁移版源码从未入库。设备连上后按本文走一遍，把读回的固件当行为基准，
再反过来修正 `modules/xiaotian/firmware/`。

## 0. 前置

- 模块板 USB 接本机，`/dev/ttyACM0`（VID:PID `1a86:55d3`）；确认不是桥板或花盆。
- esptool：`~/.espressif/python_env/idf5.5_py3.14_env/bin/esptool.py`，
  或 `export IDF_PATH=~/esp/esp-idf-5.5 && source "$IDF_PATH/export.sh"` 后用 `esptool.py`。
- **只读，不写**：`read_flash` 不碰设备状态；不要 `write_flash`、不要 `erase_flash`。

## 1. 读回整片（16 MB，含 NVS）

```bash
mkdir -p firmware-backups/xiaotian-device-$(date +%Y%m%d)
OUT=firmware-backups/xiaotian-device-$(date +%Y%m%d)/full-flash-16MB.bin
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 460800 read_flash 0 0x1000000 "$OUT"
sha256sum "$OUT" > "${OUT%.bin}.sha256"
```

拆出分区（偏移按旧分区表，若设备分区表不同以下一步实际解析为准）：

```bash
D=$(dirname "$OUT")
dd if="$OUT" of="$D/bootloader.bin"       bs=1 skip=$((0x0))       count=$((0x8000)) status=none
dd if="$OUT" of="$D/partition-table.bin"  bs=1 skip=$((0x8000))    count=$((0x1000)) status=none
dd if="$OUT" of="$D/nvs.bin"              bs=1 skip=$((0x9000))    count=$((0x6000)) status=none
```

⚠️ `nvs.bin` 含 Wi-Fi 凭据与 TLS 私钥，**不进版本库**；`full-flash` 同理。

## 2. 解析应用描述与分区表

```bash
python3 - "$D" <<'PY'
import struct, hashlib, sys, pathlib
d = pathlib.Path(sys.argv[1])
img = d/'full-flash-16MB.bin'
b = img.read_bytes()
i = b.find(struct.pack('<I', 0xABCD5432))   # esp_app_desc_t magic
def s(o, n): return b[i+o:i+o+n].split(b'\0')[0].decode('utf-8', 'replace')
print(f"app_desc @0x{i:x}")
print(f"  version={s(16,32)} project={s(48,32)} "
      f"build={s(96,16)} {s(80,16)} idf={s(112,32)}")
# 分区表在 0x8000，逐条 32 字节，直到 0xAA50 结束标记
p = b[0x8000:0x9000]
for n in range(0, 0xC00, 32):
    e = p[n:n+32]
    if e[0] == 0xAA and e[1] == 0x50: break
    label = e[12:28].split(b'\0')[0].decode()
    if not label: continue
    off, size = struct.unpack('<II', e[:8])
    print(f"  partition {label:12s} off=0x{off:08x} size=0x{size:08x}")
PY
```

把读到的 `version/project/build` 与仓库里的已知版本对照：

| 已知版本 | version | 构建时间 | 形态 |
|---|---|---|---|
| 仓库归档 v2.1.0 | `2.1.0` | Nov 18 2026 03:02:20 | HTTPS 8443 设备直连 |
| 本工程 v3.0.0（自建） | `3.0.0` | 2026-12-14 | LAN TLS 4580 标准模块 |
| **设备实机** | 待读 | 待读 | 待确认 |

如果设备版本**高于 2.1.0**，说明它是那份“源码被删”的迁移版，本工程要按它校准。

## 3. 提取行为证据（不改代码也能比对）

```bash
strings -a "$D/full-flash-16MB.bin" > /tmp/device-strings.txt
for k in module-transport-v1 fixed_hotspot_lan business_adapter https_port \
         8443 4580 pin_sha256 cert81 package_get data_lan xiaotian- \
         xiaotian.node ir_fence blocked clear; do
  printf "%-22s %s\n" "$k" "$(grep -c -- "$k" /tmp/device-strings.txt)"
done
```

判读规则：

- 出现 `business_adapter` / `8443` → 仍是设备直连形态；
- 出现 `4580` / `fixed_hotspot_lan` 但无 `business_adapter` → 已是标准模块形态；
- 出现 `data_lan` / `cert81` → 正是迁移文档描述的那版（文档写了、仓库从未有）。

## 4. 反汇编（确认采样/去抖/周期）

Xtensa 反汇编用 IDF 自带工具，不需要 Ghidra：

```bash
source ~/esp/esp-idf-5.5/export.sh
xtensa-esp32s3-elf-objdump -d --no-show-raw-insn \
  --start-address=0x42000000 "$D/full-flash-16MB.bin" > /tmp/device-disasm.txt
```

（应用镜像在 flash 里映射到 `0x42000000`；先用 `strings` 找到目标字符串的
地址线索，再按地址窗口反汇编；`xtensa-esp32s3-elf-nm` 只能用于带符号的 elf。）

需要重点确认的点（与本工程逐条对照）：

| 行为 | 本工程当前值 | 设备实际值 | 怎么看 |
|---|---|---|---|
| 红外 GPIO | `CONFIG_XT_IR_GPIO=4` | ? | `strings` 里查 GPIO 号；或看 `gpio_get_level` 调用前的立即数 |
| 去抖窗口 | 20 ms | ? | 找与 20000 比较的立即数 |
| 采样周期 | 1 ms | ? | `vTaskDelay` 参数 |
| 发布周期 | 2000 ms | ? | 网卡发送间隔，或 `PASS` p95 修 |
| 数据面端口 | 4580 | ? | 常量或 `bind` 参数 |
| 证书 CN | 81 | ? | 字符串或 `snprintf` 格式 |
| 状态字段 | enabled/mode/changes/device_state/wired/... | ? | 载荷 JSON 串 |
| 记录租约 | 5000 ms | ? | 立即数 |
| module_type | `GENERIC` | ? | 握手串 |

## 5. 用设备镜像校准本工程

1. **先对齐字段与协议**：把 `main.c` 的 `publish_status()` 字段、`module_control_service`
   的 `module_config` 字段改成设备实际发的；
2. **再对齐时序**：去抖/采样/发布/租约按设备值改（不要“优化”，先复刻）；
3. **保留差异清单**：设备若仍是 HTTPS 8443 形态，则本工程的 LAN 4580 属于**目标形态**
   而非复刻对象——在 README 里写清“哪些是设备行为、哪些是迁移目标”；
4. **重编并对照**：`strings` 计数、`esp_app_desc`、字段名逐项比对，差异必须能解释。

## 6. 归档

读回的镜像按 `firmware-backups/xiaotian-device-<日期>/` 存放，写 README：
来源 MAC、读回时间、version、sha256、形态判读结论。**不含 nvs 与整片**（若需整片回滚，
放工作区根，不入库）。
