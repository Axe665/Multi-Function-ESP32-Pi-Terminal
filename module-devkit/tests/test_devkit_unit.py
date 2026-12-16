#!/usr/bin/env python3
"""module-devkit 快速自动化测试：模板结构、四模式映射、quickstart 骨架、
package-sign/verify 与 mock（不依赖 Qt 编译，使用最小 ELF 占位验证打包链路）。"""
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
PACKAGE_TOOL = KIT / "tools" / "package_tool.py"
TRANSPORT_MODES = ("LAN", "BLE", "DUAL_BLE_FIRST", "DUAL_LAN_FIRST")


def run_cli(*args, check=False):
    command = [sys.executable, str(CLI), *map(str, args)]
    proc = subprocess.run(command, capture_output=True, text=True)
    if check and proc.returncode != 0:
        raise AssertionError(f"command failed ({proc.returncode}): {' '.join(command)}\n"
                             f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}")
    return proc


def make_fake_elf(path, arch="x86_64"):
    machine = {"x86_64": 62, "aarch64": 183}[arch]
    header = bytearray(64)
    header[0:6] = b"\x7fELF\x02\x01"
    header[18:20] = machine.to_bytes(2, "little")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(header))


class TemplateContractTests(unittest.TestCase):
    def test_template_firmware_uses_generic_runtime(self):
        main_c = (KIT / "template/firmware/main/main.c").read_text(encoding="utf-8")
        cmake = (KIT / "template/firmware/main/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn('#include "module_transport_runtime.h"', main_c)
        self.assertIn("module_transport_mode_from_kconfig()", main_c)
        self.assertIn("module_transport_package_from_kconfig()", main_c)
        self.assertIn("module_transport_package_read", main_c)
        self.assertIn("module_transport_runtime_init", main_c)
        self.assertIn("module_transport_runtime_start", main_c)
        self.assertNotIn("module_control_service", main_c + cmake)
        self.assertIn("module_transport_runtime", cmake)
        self.assertNotIn("module_control_service", cmake)
        # 模板不应复制花盆/啸天的产品业务代码。
        for product in ("pi_sensor_device", "plant", "xiaotian", "POGO_MODULE_ID"):
            self.assertNotIn(product, main_c)

    def test_template_kconfig_has_four_modes_and_package_choices(self):
        kconfig = (KIT / "template/firmware/main/Kconfig.projbuild").read_text(encoding="utf-8")
        for symbol in ("APP_PI_TRANSPORT_FIXED_HOTSPOT_LAN", "APP_PI_TRANSPORT_FIXED_BLE",
                       "APP_PI_TRANSPORT_DUAL_BLE_FIRST", "APP_PI_TRANSPORT_DUAL_LAN_FIRST",
                       "APP_PI_PACKAGE_DATA", "APP_PI_PACKAGE_HOTSPOT_HTTP"):
            self.assertIn(symbol, kconfig)
        self.assertIn("default APP_PI_PACKAGE_HOTSPOT_HTTP if APP_PI_TRANSPORT_FIXED_BLE", kconfig)
        defaults = (KIT / "template/firmware/sdkconfig.defaults").read_text(encoding="utf-8")
        self.assertIn("# CONFIG_BT_ENABLED is not set", defaults)
        self.assertNotIn("CONFIG_BT_ENABLED=y", defaults)

    def test_template_manifest_is_v3_and_allows_offline_native(self):
        manifest = json.loads((KIT / "template/manifest.json").read_text(encoding="utf-8").replace("@MODULE_ID@", "200"))
        self.assertEqual(manifest["platform_api"], 2)
        self.assertEqual(manifest["min_host_api"], 3)
        self.assertEqual(manifest["abi_version"], 1)
        self.assertIn("x86_64", manifest["host_arch"])
        self.assertIn("aarch64", manifest["host_arch"])
        self.assertIn("data_schema", manifest)
        self.assertIn("sample.demo", manifest["data_schema"]["records"])
        self.assertIn("transport.ble", manifest["permissions"])
        self.assertIn("transport.hotspot_lan", manifest["permissions"])

    def test_template_qml_advice_entry_does_not_auto_request(self):
        qml = (KIT / "template/qml/ModulePage.qml").read_text(encoding="utf-8")
        start = qml.index("function openAdvice()")
        end = qml.index("function closeAdvice()")
        block = qml[start:end]
        self.assertNotIn("requestAdviceNow", block)
        self.assertIn("loadHistory", block)
        self.assertIn('objectName: "adviceGenerateButton"', qml)
        self.assertIn("onClicked: page.requestAdviceNow()", qml)

    def test_template_gitignore_ignores_dev_secrets_and_builds(self):
        ignored = (KIT / "template/.gitignore").read_text(encoding="utf-8")
        for pattern in (".devkit/", "keys/", "*.pem", "dist/", "build/",
                        "**/embedded_package.json", "**/sdkconfig.private"):
            self.assertIn(pattern, ignored)

    def test_firmware_build_script_supports_four_modes(self):
        script = (KIT / "firmware-build.sh").read_text(encoding="utf-8")
        for mode in TRANSPORT_MODES:
            self.assertIn(mode, script)
        self.assertIn('"CONFIG_APP_PI_TRANSPORT_FIXED_BLE"', script)
        self.assertIn('"CONFIG_APP_PI_PACKAGE_HOTSPOT_HTTP"', script)
        self.assertIn('"CONFIG_APP_PI_PACKAGE_DATA"', script)
        self.assertIn('"CONFIG_BT_NIMBLE_ENABLED"', script)
        proc = subprocess.run(["bash", str(KIT / "firmware-build.sh")], capture_output=True, text=True)
        self.assertEqual(proc.returncode, 2)
        for mode in TRANSPORT_MODES:
            self.assertIn(mode, proc.stderr)

    def test_release_firmware_mode_choices_in_help(self):
        proc = run_cli("release", "--help")
        self.assertEqual(proc.returncode, 0)
        for mode in TRANSPORT_MODES:
            self.assertIn(mode, proc.stdout)

    def test_quickstart_step_order(self):
        spec = importlib.util.spec_from_file_location("devkit_mod", CLI)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        self.assertEqual(module.QUICKSTART_STEPS,
                         ("init", "validate", "test", "build", "package-sign",
                          "verify", "mock", "firmware"))


class QuickstartStructureTests(unittest.TestCase):
    def test_init_generates_agents_and_new_flow_docs(self):
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp) / "demo"
            proc = run_cli("quickstart", project, "--module-id", "233", "--name", "演示模块",
                           "--transport", "BLE", "--non-interactive", "--stop-after", "validate",
                           check=True)
            self.assertIn("[1/8] init", proc.stdout)
            self.assertIn("[2/8] validate", proc.stdout)
            self.assertIn("schema check ok", proc.stdout)
            self.assertFalse((project / ".devkit").exists())
            for path in project.rglob("*"):
                if path.is_file() and path.suffix in (".md", ".json", ".c", ".txt", ".h", ".in", ".projbuild", ".qml", ".cpp", ".cmake"):
                    text = path.read_text(encoding="utf-8", errors="ignore")
                    self.assertNotIn("@MODULE_ID@", text, str(path))
                    self.assertNotIn("@MODULE_NAME@", text, str(path))
            # 固件/构建代码不得再引用过时控制面组件（文档可以说明“不要使用”）。
            for path in list(project.rglob("*.c")) + list(project.rglob("CMakeLists.txt")):
                self.assertNotIn("module_control_service", path.read_text(encoding="utf-8"), str(path))
            manifest = json.loads((project / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["module_id"], 233)
            self.assertEqual(manifest["name"], "演示模块")
            agents = (project / "AGENTS.md").read_text(encoding="utf-8")
            self.assertIn("233", agents)
            self.assertIn("演示模块", agents)
            self.assertIn("package-sign", agents)
            self.assertIn("开发包不能直接安装到生产 Pi", agents)
            self.assertTrue((project / "firmware/main/Kconfig.projbuild").is_file())

    def test_quickstart_non_interactive_requires_missing_args(self):
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp) / "missing"
            proc = run_cli("quickstart", project, "--non-interactive")
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("--module-id", proc.stderr + proc.stdout)

    def test_ai_guide_accepts_four_modes(self):
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp) / "demo"
            run_cli("init", project, "--module-id", "234", "--name", "AI 模块", check=True)
            for mode in TRANSPORT_MODES:
                proc = subprocess.run(
                    [sys.executable, str(KIT / "ai_guide.py"), str(project),
                     "--transport", mode, "--module-id", "234"],
                    capture_output=True, text=True, check=True)
                context = (project / "AI-CONTEXT.md").read_text(encoding="utf-8")
                self.assertIn(mode, context)
                self.assertIn("quickstart", context)


class PackageAndMockTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.project = self.root / "demo"
        run_cli("init", self.project, "--module-id", "235", "--name", "打包测试", check=True)
        make_fake_elf(self.project / "build/host/libmodule.so", "x86_64")

    def sign_and_verify(self):
        sign = run_cli("package-sign", self.project, "--arch", "x86_64", check=True)
        package = self.project / "dist/package"
        public = self.project / ".devkit/keys/public.pem"
        private = self.project / ".devkit/keys/private.pem"
        self.assertTrue((package / "package.json").is_file())
        self.assertTrue((package / "package.tar.zst").is_file())
        self.assertEqual(stat.S_IMODE(private.stat().st_mode), 0o600)
        self.assertIn("不能直接安装到生产 Pi", sign.stdout + sign.stderr)
        verify = run_cli("verify", package, "--key", public, "--module-id", "235",
                         "--arch", "x86_64", check=True)
        self.assertIn('"module_id": 235', verify.stdout)
        return package, public, private

    def test_package_sign_default_dev_key_and_verify(self):
        package, public, _ = self.sign_and_verify()
        descriptor = json.loads((package / "package.json").read_text(encoding="utf-8"))["descriptor"]
        self.assertEqual(descriptor["arch"], "x86_64")
        self.assertEqual(descriptor["package_id"], "module.235-0.1.0")
        verify = run_cli("verify", package, "--key", public, "--module-id", "235",
                         "--arch", "x86_64", check=True)
        self.assertIn("verified:", verify.stdout)

    def test_package_sign_fails_without_built_library(self):
        empty = self.root / "unbuilt"
        run_cli("init", empty, "--module-id", "236", "--name", "未构建", check=True)
        proc = run_cli("package-sign", empty, "--arch", "x86_64")
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("缺少已构建的宿主库", proc.stdout + proc.stderr)

    def test_verify_rejects_tampered_archive(self):
        package, public, _ = self.sign_and_verify()
        tampered = self.root / "tampered"
        shutil.copytree(package, tampered)
        with (tampered / "package.tar.zst").open("ab") as stream:
            stream.write(b"x")
        proc = run_cli("verify", tampered, "--key", public, "--module-id", "235", "--arch", "x86_64")
        self.assertNotEqual(proc.returncode, 0)

    def test_verify_rejects_wrong_key_module_and_arch(self):
        package, public, _ = self.sign_and_verify()
        other_key_dir = self.root / "other-keys"
        subprocess.run([sys.executable, str(PACKAGE_TOOL), "keys", str(other_key_dir)], check=True)
        for args in (
            (package, "--key", other_key_dir / "public.pem", "--module-id", "235", "--arch", "x86_64"),
            (package, "--key", public, "--module-id", "236", "--arch", "x86_64"),
            (package, "--key", public, "--module-id", "235", "--arch", "aarch64"),
        ):
            proc = run_cli("verify", *args)
            self.assertNotEqual(proc.returncode, 0, f"unexpectedly verified: {args}")

    def test_package_tool_verify_subcommand(self):
        package, public, _ = self.sign_and_verify()
        proc = subprocess.run(
            [sys.executable, str(PACKAGE_TOOL), "verify", str(package), str(public), "235", "x86_64"],
            capture_output=True, text=True, check=True)
        self.assertIn('"abi_version": 1', proc.stdout)

    def test_mock_lan_tls_full_loop(self):
        package, public, _ = self.sign_and_verify()
        proc = run_cli("mock", package, "--key", public, "--module-id", "235",
                       "--arch", "x86_64", "--transport", "LAN", "--token", "unit-token",
                       check=True)
        for expected in ("TLS 指纹固定与 CN=module_id 通过", "tls-pin+cn+session_open+session_ready",
                         "ping+pong", "package_get+package_chunk(package.json+package.tar.zst)",
                         "data-command+data-event", "session_close+disconnect_ack",
                         "本地 mock 覆盖 LAN/TLS"):
            self.assertIn(expected, proc.stdout)
        self.assertIn("不连接真实 Pi", proc.stdout)

    def test_mock_rejects_bad_key_or_broken_package(self):
        package, public, _ = self.sign_and_verify()
        other_key_dir = self.root / "other-keys2"
        subprocess.run([sys.executable, str(PACKAGE_TOOL), "keys", str(other_key_dir)], check=True)
        proc = run_cli("mock", package, "--key", other_key_dir / "public.pem",
                       "--module-id", "235", "--arch", "x86_64", "--transport", "LAN")
        self.assertNotEqual(proc.returncode, 0)
        # 缺少 package.tar.zst 时 mock 阶段明确失败。
        broken = self.root / "broken"
        broken.mkdir()
        shutil.copy(package / "package.json", broken / "package.json")
        proc = run_cli("mock", broken, "--key", public, "--module-id", "235",
                       "--arch", "x86_64", "--transport", "LAN")
        self.assertNotEqual(proc.returncode, 0)

    def test_mock_ble_and_dual_frame_layer_boundary(self):
        if not shutil.which("gcc") or not shutil.which("bash"):
            self.skipTest("协议帧层自检需要 gcc/bash")
        if not any(Path(path).is_file() for path in ("/usr/include/cjson/cJSON.h", "/usr/include/cJSON.h")):
            self.skipTest("协议帧层自检需要 libcjson 开发头")
        package, public, _ = self.sign_and_verify()
        for mode in ("BLE", "DUAL_BLE_FIRST", "DUAL_LAN_FIRST"):
            proc = run_cli("mock", package, "--key", public, "--module-id", "235",
                           "--arch", "x86_64", "--transport", mode, check=True)
            self.assertIn("[mock-frame]", proc.stdout)
            self.assertIn("协议帧层主机自检 PASS", proc.stdout)
            self.assertIn("真实 BLE GATT、SMP 加密、BlueZ 配对", proc.stdout)
            if mode == "BLE":
                self.assertIn("BLE-only 不执行 LAN/TLS 业务闭环", proc.stdout)
                self.assertNotIn("mock-lan] TLS 指纹固定", proc.stdout)
            else:
                self.assertIn("以上只验证 " + mode + " 的 LAN lane", proc.stdout)
                self.assertIn("ok tls-pin+cn+session_open+session_ready", proc.stdout)


if __name__ == "__main__":
    unittest.main()
