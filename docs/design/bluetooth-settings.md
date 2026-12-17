# 蓝牙连接设置页与 BlueZ 后端

> 文档入口：[项目文档总索引](../README.md) · [BLE / LAN 传输路线](module-ble-transport.md) · [设置界面设计系统](settings-design-system.md)

本文补充 [module-ble-transport.md](module-ble-transport.md) §5 与
[settings-design-system.md](settings-design-system.md) 的分类/图标约定，记录
“蓝牙连接”页的边界、数据来源与配对助手权限方案。

## 1. 页面

- 设置分类：key `bluetooth`，标题「蓝牙连接」，左栏短名「蓝牙」，位置紧跟
  「网络」（索引 1）；`SettingsPage.defaultCategories`、`Main.settingsCategoryKeys`
  与 `Main.pageComponents` 三处同序。分类跳转与激活判断使用
  `Main.settingsCategoryIndex("key")`，不再写死下标。
- 页面文件：`pi_terminal/qml/BluetoothSettingsPage.qml`。所有已登录非访客用户可
  操作，没有管理员专属动作。访客仍然只能看到「设备与模块」。
- 结构：
  1. 「蓝牙」：适配器电源开关；不可用时显示原因并提供刷新。
  2. 「蓝牙设备」：扫描启停（分组标题右侧）、已知设备列表、配对/取消/忘记、
     展开后按设备声明的 profile UUID 连接/断开。
  3. 配对助手不可用与操作失败提示（`SettingsHint`，错误才提示）。
- 配对码/确认用模态 `Popup`：`DisplayPinCode/DisplayPasskey` 显示配对码，
  `RequestConfirmation/RequestAuthorization/AuthorizeService` 显示确认/拒绝，
  `RequestPinCode/RequestPasskey` 显示输入框（Passkey 只接受 1–6 位数字）。
  `RequestPinCode` 接受 1–16 位字母数字。对话框不能点外部关闭，取消即
  `Device1.CancelPairing`；配对码属性由 `BluetoothManager` 暴露给 QML。
- 系统工具快捷面板（`quickBluetoothTile`）保留，作为快速开关；设置页是配对的
  唯一入口。

## 2. 数据来源与过滤

- 后端在独立的 `QDBusConnection`（`orpi-bluez`）上访问系统总线，通过
  `org.freedesktop.DBus.ObjectManager.GetManagedObjects` 枚举
  `org.bluez.Adapter1` / `org.bluez.Device1`，并监听 `InterfacesAdded`、
  `InterfacesRemoved`、`PropertiesChanged`（见 `src/bluetooth/BlueZSignalReceiver.*`、
  `BlueZModel.*`、`BlueZWire.*`）。
- BlueZ 是已知设备、配对状态、连接状态的唯一事实来源；应用不做“未配对设备
  稍后再连”的缓存。`BlueZModel` 只是 BlueZ 对象管理器的当前投影。
- 宿主接线：`BluetoothManager::instance().setModuleAddresses({...})` 注入当前所有模块
  BLE 地址（产品 profile 的 `ble.address` 与模块上报的 `ble_address`）；这是过滤
  集合的唯一来源。QML 侧页面优先取宿主 context property `bluetoothManager`，没有
  时回退到 `Terminal.Native.BluetoothLink`（`src/ui/TerminalUi.cpp` 注册的同一
  `BluetoothManager::instance()`），因此传输层、设置页和 `ensurePaired` 共用一份
  实例。宿主尚未注入地址集合时页面仍能工作，但模块地址过滤只靠 C++ 动作层兜底。
- 模块地址（宿主从产品 profile / 模块上报 `ble_address` 注入）在两层被排除：
  - QML：`visibleDevices` 先按 `moduleAddresses` 过滤，动作函数再
    `isModuleAddress()` 检查；
  - C++：`devices` 列表过滤，`pairDevice/forgetDevice/connectProfile` 对模块地址
    直接拒绝并提示由「设备与模块」页管理。
  `ensurePaired(address, callback)` 是传输层专用入口，允许模块地址；它用
  `Device1.Pair` 完成真实配对，必要时先 `Connect()` 再重试一次 `Pair()`，失败时
  在回调里给中文原因。已配对立即成功；设备尚未被 BlueZ 发现时短暂启动发现并等待
  （最长 15 s），不保存应用级设备表。
- 配对助手缺失时 `Pair()` 可能失败；`ensurePaired` 会先尝试，最终把
  `pairingAgentReason` 或 BlueZ 错误映射为中文回调。

## 3. 配对助手（org.bluez.Agent1）

- 独立对象路径 `/org/orpi/terminal/agent`，在 `orpi-bluez` 连接上注册
  `org.bluez.Agent1`，以 `KeyboardDisplay` 能力注册并请求为默认 agent
  （`org.bluez.AgentManager1.RegisterAgent` / `RequestDefaultAgent`）。
- 实现方法：`RequestPinCode`、`DisplayPinCode`、`RequestPasskey`、
  `DisplayPasskey`、`RequestConfirmation`、`RequestAuthorization`、
  `AuthorizeService`、`Cancel`、`Release`。需要用户输入的请求通过
  `QDBusContext::setDelayedReply(true)` 挂起，用户在 QML 确认/输入后才回复
  D-Bus，拒绝回 `org.bluez.Error.Rejected`。
- 模块 BLE 固件为 `NoInputNoOutput` + Just Works；BlueZ 不会要求输入配对码，
  `ensurePaired` 的 Pair 路径不依赖用户操作。设置页也支持手机/耳机等
  需要数字比较或 PIN 的设备。
- 普通用户通常只能调用 `Adapter1`/`Device1`，`AgentManager1` 在很多发行版上
  只对 root 或 `bluetooth` 组开放。注册失败（`AccessDenied`/`NotAuthorized`）时
  后端不崩溃：`available` 仍可为 `true`（适配器、扫描、电量开关、忘记设备可用），
  但 `pairingAgentAvailable=false`，`pairingAgentReason` 给出中文原因，页面显示
  “配对助手不可用”提示。交互式配对将失败；Just Works 是否能由 BlueZ 直接完成
  取决于发行版策略，后端不会假装成功。

### 3.1 所需 D-Bus policy（安装包自动写入）

系统总线需要允许运行终端的用户向 `org.bluez` 发送
`org.bluez.AgentManager1` 调用，并允许它接收 `Agent1` 回调。Debian 自带的
`bluetooth.conf` 只放行普通用户发往 `org.bluez` 的设备操作，没有开放上述
接口，因此包的 `postinst` 会按实际终端用户生成
`/etc/dbus-1/system.d/orpi-bluetooth.conf`：

```xml
<policy user="raspberrypi">
  <allow send_destination="org.bluez"/>
  <allow send_interface="org.bluez.Agent1"/>
  <allow send_interface="org.bluez.AgentManager1"/>
  <allow send_interface="org.freedesktop.DBus.ObjectManager"/>
  <allow send_interface="org.freedesktop.DBus.Properties"/>
</policy>
```

- 安装时只修改带 `Orange Pi Terminal: bluetooth agent policy` 标记的文件；
  如果管理员已经自写同名文件，安装器保留该文件并提示，不覆盖。
- 写入后调用 `org.freedesktop.DBus.ReloadConfig`；如果当前会话仍报
  `AccessDenied`，重新登录或重启一次即可。
- 卸载时只删除上述带标记的文件，并再次让系统总线重载策略。该策略不把用户
  加入 `bluetooth` 组，也只覆盖本机桌面终端用户。
- 开放 `AgentManager1` 等于允许该用户注册/替换默认配对助手，应按本机威胁模型
  评估。若不愿开放，可改成第 3.2 节的特权助手方案。

### 3.2 特权助手方案（本轮未实现提权）

若不想给桌面用户开放 `AgentManager1`，可增加一个以 root 或 `bluetooth` 组运行
的小型助手（独立 systemd 服务）：助手在系统总线上注册 `org.bluez.Agent1`，
通过本地 Unix socket/IPC 把 PIN/Passkey/确认请求转给终端，操作员在终端上
确认后再由助手回 D-Bus。终端只负责展示与提交结果，不直接调用
`AgentManager1`。助手需要限制调用方 UID、校验请求来源，并对配对码做短时
一次性令牌，避免任意本地进程冒充配对确认。该方案不在本轮范围内；本轮采用
“尝试注册，权限不足则降级提示”的策略。

## 4. Profile 与明确不做的事

- 每设备只使用 BlueZ `Device1` 声明的 `UUIDs`，通过
  `ConnectProfile(uuid)` / `DisconnectProfile(uuid)` 连接或断开。常见 Bluetooth
  SIG profile UUID 映射为中文名（`bluetoothProfileName`，见
  `src/bluetooth/BlueZModel.cpp`），未知 UUID 原样显示。
- 不管理音频 codec、音频路由、RFCOMM/SPP 数据通道、BLE GATT 数据；这些 UUID
  即使出现在设备声明中，设置页也只按通用 profile 行展示/转发连接动作，不做
  专门的数据面管理。
- 模块 BLE 的配对/连接仍在「设备与模块」页的模块区；旧「配对」区不新增模块
  入口。

## 5. 验证入口

```sh
cd pi_terminal
cmake -S . -B build-bt -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_PREFIX_PATH=/opt/Qt/6.5.3/gcc_64
cmake --build build-bt --target terminal_bluetooth bluetooth_manager_test \
      bluetooth_settings_qml_test --parallel 8
cd build-bt
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
  ./bluetooth_manager_test
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
  ./bluetooth_settings_qml_test
```

- `bluetooth_manager_test`：地址归一化、模块地址过滤、ObjectManager 镜像、
  profile 名称和错误文案、`ensurePaired` 无效地址单次中文回调、分类 key 顺序与
  “无写死分类下标”静态检查。
- `bluetooth_settings_qml_test`：不可用态、模块设备不从列表/动作漏出、设备与
  profile 行、配对码/确认/PIN 输入对话框、忘记设备行内二次确认、扫描与开关。
- 有 BlueZ 的机器上需再人工检查：适配器开关、扫描启停、真实设备配对/取消/
  忘记、profile 连接/断开，以及普通用户下 `AgentManager1` 被拒时的降级提示。
