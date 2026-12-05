# 测试模式：测试脚本自动同步（2026-11-12）

开发者选项 → 测试模式原来的发现逻辑有两处不完整：

1. **python / node 是写死的清单**（6 个 python、3 个 node）。本轮新增的
   `tests/wifi_failover_test.py` 不会出现；`contracts_test.py`、`schema_tool_test.py`
   也不在清单里。要加脚本就得回来改 `TestRunner.cpp`。
2. **部署版找不到构建目录**。`findBuildDir()` 只看 `ORANGE_PI_TEST_BUILD` / `BUILD_DIR`
   环境变量和「二进制所在目录 / 上一级」。从 `/usr/bin/orange_pi_terminal` 启动时这些
   都不是构建树，`ctest` 一组直接为空，面板里只剩那几个硬编码脚本。

修法：**能扫的都扫，能烘的都烘。**

## 1. 脚本按目录扫描

| 目录 | 类型 | 数量 |
|---|---|---|
| `pi_terminal/tests/*.py` | python | 10 |
| `pi_terminal/tools/tests/*.py` | python | 1（模块安装助手） |
| `tools/tests/*.py` | python | 1（devkit 同步） |
| `pi_terminal/tests/*.cjs` | node | 3 |

仓库里有两处 `tools/tests`，两处都扫。以后新加脚本只要放进这几个目录，下次打开
测试模式就能看到，不用改代码。

需要固定参数才能单独跑的驱动脚本，补上与 ctest 一致的默认参数（否则点开只看到
argparse 的 usage）：

| 脚本 | 默认参数 |
|---|---|
| `run_ui_audit.py` | `orange_pi_terminal <build>/ui-audit-panel` |
| `screenshot_regression.py` | `orange_pi_terminal <build>/screenshot-regression-panel` |
| `run_integration.py` | `<build>` |

这几个连同 `run_media_browser_tests.py` 标成 heavy，面板里按分组跑时会先确认。

## 2. 构建期烘焙目录 + 可选配置文件

`terminal_core_base` 增加两个编译期宏：

```cmake
ORANGE_PI_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
ORANGE_PI_TEST_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}"
```

`findBuildDir()` / 源码根候选链变成：

```
ORANGE_PI_TEST_BUILD / BUILD_DIR 环境变量
→ /etc/orange-pi-terminal/test-mode.json 的 build_dir / source_root
→ 构建期烘焙的目录
→ 二进制所在目录 / 上一级
```

部署机换位置或换了构建树时，写一个配置文件即可：

```json
{"build_dir": "/home/user/repo/.orpi-test-build", "source_root": "/home/user/repo"}
```

（配置路径可用 `ORANGE_PI_TEST_CONFIG` 覆盖。）

## 3. 两个坑

- **路径是 UTF-8**：`QString::fromLatin1(ORANGE_PI_TEST_SOURCE_DIR)` 会把 `文档` 这类
  目录名变成非法路径，发现直接失败。必须 `fromUtf8`。
- **QML 方法签名别再动**：这轮顺手加的 `--preview-settings` / `--preview-panel` 走新方法
  `auditPageWithSettings`，`auditPage` 保持一参（QML 方法按参数个数导出，加参数会让
  原有的 `invokeMethod(page)` 全部失败）。

## 4. 命令行同源导出

新增 `--list-tests`：打印与面板同一套发现结果后退出，用来核对同步情况（不必开界面点）。

```console
$ orange_pi_terminal --list-tests | tail -4
python     py:wifi_failover_test.py           ok
python     py:test_module_install_helper.py   ok
node       node:weather_math_test.cjs         ok
$ orange_pi_terminal --list-tests | wc -l
113
```

当前总数：**98 个 ctest + 12 个 python 脚本 + 3 个 node 脚本 = 113**。

## 5. 验证

- `test_runner_discovery` 新增两个用例：
  - `scriptsAndTestsSyncAutomatically`：新加的 `ctest:wifi_failover`、`py:wifi_failover_test.py`、
    两处 `tools/tests` 脚本、3 个 node 脚本都在，且驱动脚本带默认参数；
  - `discoveryWorksWithoutEnvironment`：清空环境变量后靠烘焙目录仍能发现 ctest。
- `ctest` 98/98；部署 + `verify_install.sh` 全绿；`--list-tests` 在部署版上输出 113 条。
