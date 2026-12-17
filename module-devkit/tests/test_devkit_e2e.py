#!/usr/bin/env python3
"""module-devkit 端到端测试（需要 Qt 6.5.3；固件部分需要 ESP-IDF，缺失时明确 skip）。

在干净临时目录从空项目跑 quickstart：
- 离线部分：宿主构建、package-sign、本地验签、mock LAN/TLS 闭环、开发密钥/凭据生成本地且不入库；
- 固件部分：ESP-IDF 可用时构建 LAN 固件，并逐一构建 BLE/DUAL_BLE_FIRST/DUAL_LAN_FIRST，
  核对四模式 Kconfig 映射。BLE 真实 GATT/BlueZ 链路仍需真机验收，本测试不宣称验证。
"""
import importlib.util
import json
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

KIT = Path(__file__).resolve().parents[1]
CLI = KIT / "module_devkit.py"
TRANSPORT_MODES = ("LAN", "BLE", "DUAL_BLE_FIRST", "DUAL_LAN_FIRST")


def load_devkit_module():
    spec = importlib.util.spec_from_file_location("devkit_mod_e2e", CLI)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def run_cli(*args, timeout=900):
    command = [sys.executable, str(CLI), *map(str, args)]
    proc = subprocess.run(command, capture_output=True, text=True, timeout=timeout)
    if proc.returncode != 0:
        raise AssertionError(f"command failed ({proc.returncode}): {' '.join(command)}\n"
                             f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}")
    return proc


def assert_generated_material_ignored(test, project):
    """用 git 检查开发密钥/凭据/构建产物都未进入跟踪文件。"""
    subprocess.run(["git", "-C", str(project), "init", "-q"], check=True)
    ignored = (
        ".devkit/keys/private.pem",
        ".devkit/keys/public.pem",
        ".devkit/dev-token",
        ".devkit/dev-sdkconfig",
        "build/host/libmodule.so",
        "dist/package/package.json",
        "dist/package/package.tar.zst",
        "firmware/embedded_package.json",
        "firmware/embedded_package.tar.zst",
    )
    for rel in ignored:
        proc = subprocess.run(["git", "-C", str(project), "check-ignore", "-q", rel])
        test.assertEqual(proc.returncode, 0, f"generated file is not gitignored: {rel}")
    subprocess.run(["git", "-C", str(project), "add", "-A"], check=True)
    staged = subprocess.run(["git", "-C", str(project), "diff", "--cached", "--name-only"],
                            capture_output=True, text=True, check=True).stdout.splitlines()
    for name in staged:
        test.assertFalse(name.startswith((".devkit/", "build", "dist/")), f"staged generated file: {name}")
        test.assertNotIn("embedded_package", name)
        test.assertFalse(name.endswith(".pem"), f"staged key file: {name}")
        test.assertNotIn(Path(name).name, ("dev-token", "dev-sdkconfig", "sdkconfig.private",
                                           "sdkconfig", "sdkconfig.old", "dependencies.lock"),
                         f"staged generated config: {name}")
    private = project / ".devkit/keys/private.pem"
    test.assertEqual(stat.S_IMODE(private.stat().st_mode), 0o600)
    sdkconfig = project / ".devkit/dev-sdkconfig"
    if sdkconfig.exists():
        test.assertEqual(stat.S_IMODE(sdkconfig.stat().st_mode), 0o600)
        text = sdkconfig.read_text(encoding="utf-8")
        test.assertIn('CONFIG_APP_PI_DATA_PASSWORD=""', text)
        test.assertNotIn("BEGIN PRIVATE KEY", text)
    token_path = project / ".devkit/dev-token"
    if token_path.exists():
        token = token_path.read_text(encoding="utf-8").strip()
        test.assertTrue(token)
        for needle in (token, "BEGIN PRIVATE KEY"):
            proc = subprocess.run(["git", "-C", str(project), "grep", "--cached", "-F", "-l", needle],
                                  capture_output=True, text=True)
            test.assertEqual(proc.returncode, 1,
                             f"secret text {needle!r} leaked into tracked files:\n{proc.stdout}")


class QuickstartEndToEndTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        mod = load_devkit_module()
        cls.mod = mod
        cls.qt_prefix = mod.default_qt_prefix()
        cls.missing = []
        if not cls.qt_prefix:
            cls.missing.append("Qt 6.5.3")
        if not shutil.which("cmake") or not shutil.which("ctest"):
            cls.missing.append("cmake/ctest")
        if not shutil.which("zstd"):
            cls.missing.append("zstd")
        try:
            import cryptography  # noqa: F401
        except ImportError:
            cls.missing.append("python cryptography")
        cls.idf_available = bool(shutil.which("idf.py") or mod.find_idf_export())

    def test_quickstart_offline_lan_flow(self):
        if self.missing:
            self.skipTest("缺少依赖: " + ", ".join(self.missing))
        with tempfile.TemporaryDirectory(prefix="devkit-e2e-offline-") as tmp:
            project = Path(tmp) / "module"
            proc = run_cli("quickstart", project, "--module-id", "241", "--name", "端到端离线",
                           "--transport", "LAN", "--arch", "native", "--non-interactive",
                           "--skip-firmware")
            output = proc.stdout + proc.stderr
            for marker in ("[1/8] init", "[2/8] validate", "[3/8] test", "[4/8] build",
                           "[5/8] package-sign", "[6/8] verify", "[7/8] mock", "[8/8] firmware",
                           "offline tests passed", "signed package ready", "verified:",
                           "tls-pin+cn+session_open+session_ready", "ping+pong",
                           "package_get+package_chunk(package.json+package.tar.zst)",
                           "data-command+data-event", "session_close+disconnect_ack",
                           "quickstart 完成"):
                self.assertIn(marker, output)
            self.assertTrue((project / "build/host/libmodule.so").is_file())
            self.assertTrue((project / "dist/package/package.json").is_file())
            self.assertTrue((project / "dist/package/package.tar.zst").is_file())
            self.assertTrue((project / ".devkit/keys/private.pem").is_file())
            self.assertTrue((project / ".devkit/keys/public.pem").is_file())
            self.assertFalse((project / ".devkit/dev-sdkconfig").exists())
            descriptor = json.loads((project / "dist/package/package.json").read_text(encoding="utf-8"))["descriptor"]
            self.assertEqual(descriptor["arch"], "x86_64")
            self.assertEqual(descriptor["module_id"], 241)
            assert_generated_material_ignored(self, project)

    def test_quickstart_full_flow_with_firmware_and_four_modes(self):
        if self.missing:
            self.skipTest("缺少依赖: " + ", ".join(self.missing))
        if not self.idf_available:
            self.skipTest("未找到 ESP-IDF（export.sh/idf.py），跳过固件构建")
        with tempfile.TemporaryDirectory(prefix="devkit-e2e-full-") as tmp:
            project = Path(tmp) / "module"
            proc = run_cli("quickstart", project, "--module-id", "242", "--name", "端到端全流程",
                           "--transport", "LAN", "--arch", "native", "--non-interactive")
            output = proc.stdout + proc.stderr
            for marker in ("offline tests passed", "signed package ready", "verified:",
                           "package_get+package_chunk(package.json+package.tar.zst)",
                           "data-command+data-event", "[8/8] firmware", "firmware image:",
                           "quickstart 完成"):
                self.assertIn(marker, output)
            lan_bin = project / "build/firmware-lan/module_firmware.bin"
            self.assertTrue(lan_bin.is_file(), "LAN 固件产物缺失")
            self.assertTrue((project / ".devkit/dev-sdkconfig").is_file())
            self.assertTrue((project / ".devkit/dev-token").is_file())
            assert_generated_material_ignored(self, project)

            # 核对四模式 Kconfig 映射；BLE/双模的真实 GATT/BlueZ 仍需真机验收。
            expectations = {
                "LAN": {
                    "CONFIG_APP_PI_TRANSPORT_FIXED_HOTSPOT_LAN=y",
                    "CONFIG_APP_PI_PACKAGE_DATA=y",
                    "# CONFIG_BT_ENABLED is not set",
                },
                "BLE": {
                    "CONFIG_APP_PI_TRANSPORT_FIXED_BLE=y",
                    "CONFIG_APP_PI_PACKAGE_HOTSPOT_HTTP=y",
                    "CONFIG_BT_ENABLED=y",
                    "CONFIG_BT_NIMBLE_ENABLED=y",
                    "CONFIG_BT_NIMBLE_NVS_PERSIST=y",
                },
                "DUAL_BLE_FIRST": {
                    "CONFIG_APP_PI_TRANSPORT_DUAL_BLE_FIRST=y",
                    "CONFIG_APP_PI_PACKAGE_DATA=y",
                    "CONFIG_BT_ENABLED=y",
                    "CONFIG_BT_NIMBLE_ENABLED=y",
                    "CONFIG_BT_NIMBLE_NVS_PERSIST=y",
                },
                "DUAL_LAN_FIRST": {
                    "CONFIG_APP_PI_TRANSPORT_DUAL_LAN_FIRST=y",
                    "CONFIG_APP_PI_PACKAGE_DATA=y",
                    "CONFIG_BT_ENABLED=y",
                    "CONFIG_BT_NIMBLE_ENABLED=y",
                    "CONFIG_BT_NIMBLE_NVS_PERSIST=y",
                },
            }
            for mode in TRANSPORT_MODES[1:]:
                proc = run_cli("firmware", project, "--mode", mode)
                self.assertIn("firmware image:", proc.stdout)
                bin_path = project / "build" / f"firmware-{mode.lower()}" / "module_firmware.bin"
                self.assertTrue(bin_path.is_file(), f"{mode} 固件产物缺失")
                sdkconfig = project / "build" / f"firmware-{mode.lower()}" / "sdkconfig.private"
                text = sdkconfig.read_text(encoding="utf-8")
                for expected in expectations[mode]:
                    self.assertIn(expected, text, f"{mode} 缺少配置 {expected}")
                self.assertIn("# CONFIG_BT_BLUEDROID_ENABLED is not set", text)
            lan_sdkconfig = project / "build/firmware-lan/sdkconfig.private"
            lan_text = lan_sdkconfig.read_text(encoding="utf-8")
            for expected in expectations["LAN"]:
                self.assertIn(expected, lan_text)


if __name__ == "__main__":
    unittest.main()
