# §4.4 attachments、导出确认与 §8.5 演示数据（2026-11-10）

## 1. attachments 声明（§4.4）

- `DataSchema` 解析 `data_schema.attachments`（可选 bool）：
  - 非 bool → `data_schema.attachments must be bool`，整个 schema 无效；
  - 缺省 false；
- `FileApi` 增加构造参数与 `attachments` 只读属性：
  - 未声明时，读写 `appRoot/attachments/` 前缀的路径返回
    `attachments not declared`；
  - 声明后仍需管理员 `moduleFileAllowed` 授权（两层独立）。
- `ModulePageHost` 当前传 `false`；模块安装器把 manifest 的 `attachments` 传进来即可放开
  （接线点已留，见残余）。

## 2. 导出前确认（§4.4）

- QML 设置 → 隐私与数据：导出建议/导出我的数据先弹 `Dialog` 确认，
  文案说明"文件只写到本机导出目录"，确认后才调
  `hypervisorClient.exportAdvice()` / `exportL0()`；
- 确认与 24 h 写授权是两层：确认是每次操作的用户动作，授权是目录级时限。

## 3. 演示数据注入（§8.5）

`tools/demo/seed_demo_data.py`：

```sh
tools/demo/seed_demo_data.py --days 7 --seed 42
# 默认 socket: $XDG_RUNTIME_DIR/mt-hypervisor/hypervisor.sock
```

- 以 `demo-01`…`demo-05` 五个 uid 依次 `hello`；
- 每天 08:00/20:00 两个时段生成血压记录，`backfill=true` 走 7 天通道，
  使 7 天同时段基线可用；
- 只进 daemon 特征库与 analytics（演示数据），**不写用户 SQLCipher 库**；
- 与 `DemoMode` 的 5 条同意记录（`--demo` 时写入）配套使用；
- 不把 mock 数据混入真实用户：脚本用独立 uid，真实用户数据仍在自己的库里。

## 4. 验证

```sh
data_schema_test                 # 11/11（attachments bool 解析、非法类型拒绝）
ui_responsive_touch              # 1024×600 通过
ui_highdpi_touch                 # 1.5× 缩放下 flaky（scroll/card preview 交替），重试第 3 次通过
python3 -m py_compile tools/demo/seed_demo_data.py
```

## 5. 残余

- `ModulePageHost` 尚未从 manifest 读取 `attachments`（需要模块安装器把
  `DataSchema::attachments()` 传到 `FileApi` 构造）；
- 演示数据脚本依赖 daemon 运行；注入后重启 daemon 会丢失内存特征（演示可接受）；
- 72 h 稳定性、三台真机仍属部署批次。
