#!/usr/bin/env python3
"""CTest entry point for 方案 §11.1「双网切换：WiFi 降级 30 s 内切有线」。

orpi-wifi-failover.sh 依赖 NetworkManager，真机上没法在 CI/开发机复现，所以这里
用 PATH 注入的假 nmcli / ping / ip / logger 覆盖它的全部判定分支，测的是脚本
自己的判定逻辑，不是 NetworkManager 的行为。

覆盖的分支（与脚本里的注释一一对应）：
  1. 没有 WiFi 接口（纯有线/开发机）→ 完全不动，避免把「无 WiFi」误判成掉线；
  2. 有线已激活 → 清失败计数，不重复 up；
  3. WiFi 没连上 → 立即切有线；
  4. WiFi 连着且探测通达 → 清失败计数；
  5. WiFi 连着但连续 3 次探测失败 → 第 3 次切有线；
  6. daemon 写了 mqtt keepalive 丢包标记 → 不等探测，立即切有线；
  7. 没有有线连接配置 → 不动（不能因为切不了就去动 WiFi）；
  8. 宿主机没有 nmcli → 直接退出 0。

另外校验 §11.1 的 30 s 预算：timer 周期 × 探测次数必须小于 30 s。
"""
from __future__ import annotations

import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

PI_ROOT = Path(__file__).resolve().parents[1]
SCRIPT = PI_ROOT / "packaging" / "orpi-wifi-failover.sh"
TIMER = PI_ROOT / "packaging" / "orpi-wifi-failover.timer"
SERVICE = PI_ROOT / "packaging" / "orpi-wifi-failover.service"
ETH_CONN = "Wired connection 1"


def fail(message: str) -> None:
    raise AssertionError(message)


def expect(condition: bool, message: str) -> None:
    if not condition:
        fail(message)


def write_fakes(bindir: Path) -> None:
    """假命令只做两件事：记录被怎么调用、按环境变量决定输出。"""
    (bindir / "nmcli").write_text(
        """#!/bin/sh
case "$*" in
  "-t -f DEVICE device status")
    [ "${FAKE_WIFI_PRESENT:-1}" = 1 ] && printf '%s\\n' "${FAKE_WIFI_IF:-wlan0}"
    ;;
  "-t -f DEVICE,STATE device status")
    [ "${FAKE_WIFI_PRESENT:-1}" = 1 ] && \\
        printf '%s\\n' "${FAKE_WIFI_IF:-wlan0}:${FAKE_WIFI_STATE:-disconnected}"
    printf '%s\\n' "${FAKE_ETH_IF:-eth0}:${FAKE_ETH_STATE:-disconnected}"
    ;;
  "-t -f NAME,TYPE connection show")
    [ -n "${FAKE_ETH_CONN:-}" ] && printf '%s\\n' "${FAKE_ETH_CONN}:802-3-ethernet"
    printf '%s\\n' "lo:loopback"
    ;;
  "connection up "*)
    printf '%s\\n' "up $*" >> "$FAKE_NMCLI_UP_LOG"
    exit "${FAKE_NMCLI_UP_RC:-0}"
    ;;
esac
exit 0
""")
    (bindir / "ping").write_text(
        """#!/bin/sh
printf '%s\\n' "$*" >> "$FAKE_PING_LOG"
exit "${FAKE_PING_RC:-0}"
""")
    (bindir / "ip").write_text(
        """#!/bin/sh
printf '%s\\n' "${FAKE_IP_ROUTE_OUT:-}"
""")
    (bindir / "logger").write_text(
        """#!/bin/sh
printf '%s\\n' "$*" >> "$FAKE_LOGGER_LOG"
""")
    for name in ("nmcli", "ping", "ip", "logger"):
        (bindir / name).chmod(0o755)


class Scenario:
    """一次脚本运行的沙箱：独立的 bin/、state 计数文件和调用日志。"""

    def __init__(self, root: Path) -> None:
        self.dir = root
        self.dir.mkdir(parents=True)
        self.bindir = root / "bin"
        self.bindir.mkdir()
        write_fakes(self.bindir)
        self.state = root / "failover-state"
        self.mqtt_miss = root / "mqtt-miss"
        self.nmcli_up_log = root / "nmcli-up.log"
        self.ping_log = root / "ping.log"
        self.logger_log = root / "logger.log"

    def run(self, **env_overrides: str) -> int:
        env = {
            "PATH": f"{self.bindir}:/usr/bin:/bin",
            "LC_ALL": "C",
            "FAKE_WIFI_IF": "wlan0",
            "FAKE_ETH_IF": "eth0",
            "FAKE_ETH_CONN": ETH_CONN,
            "FAKE_NMCLI_UP_LOG": str(self.nmcli_up_log),
            "FAKE_PING_LOG": str(self.ping_log),
            "FAKE_LOGGER_LOG": str(self.logger_log),
            "ORPI_FAILOVER_STATE": str(self.state),
            "ORPI_FAILOVER_MQTT_MISS": str(self.mqtt_miss),
        }
        env.update(env_overrides)
        result = subprocess.run([str(SCRIPT)], env=env, text=True, capture_output=True)
        # set -eu 的脚本不该有非零退出码，任何分支上的意外都要报出来。
        expect(result.returncode == 0,
               f"script exited {result.returncode}: {result.stderr.strip()}")
        return result.returncode

    def switches(self) -> list[str]:
        if not self.nmcli_up_log.exists():
            return []
        return [line for line in self.nmcli_up_log.read_text().splitlines() if line.strip()]

    def pings(self) -> list[str]:
        if not self.ping_log.exists():
            return []
        return [line for line in self.ping_log.read_text().splitlines() if line.strip()]

    def counter(self) -> str | None:
        return self.state.read_text().strip() if self.state.exists() else None


def check_deadline_budget() -> None:
    """§11.1「30 s 内切有线」：timer 周期 × 连续失败次数必须留出余量。"""
    timer = TIMER.read_text()
    period = re.search(r"^OnUnitActiveSec=(\d+)s$", timer, re.MULTILINE)
    expect(period is not None, "orpi-wifi-failover.timer 缺少 OnUnitActiveSec")
    need_fails = re.search(r"^Environment=ORPI_FAILOVER_FAILS=(\d+)$",
                           SERVICE.read_text(),
                           re.MULTILINE)
    expect(need_fails is not None, "service 未固定 ORPI_FAILOVER_FAILS")
    detection = int(period.group(1)) * int(need_fails.group(1))
    expect(detection < 30,
           f"最坏检测时间 {detection}s（{period.group(1)}s × {need_fails.group(1)}）不低于 30 s")


def scenario_wifi_absent(root: Path) -> None:
    """纯有线部署：没有 wlan0 时不能把「无 WiFi」当掉线去 up 有线。"""
    sandbox = Scenario(root / "wifi-absent")
    sandbox.run(FAKE_WIFI_PRESENT="0", FAKE_ETH_STATE="disconnected")
    expect(sandbox.switches() == [], "无 WiFi 接口时不应切换")
    expect(sandbox.counter() is None, "无 WiFi 接口时不应写失败计数")


def scenario_wired_already_up(root: Path) -> None:
    """有线已激活：清掉历史失败计数后退出，不重复 up。"""
    sandbox = Scenario(root / "wired-up")
    sandbox.state.write_text("2")
    sandbox.run(FAKE_WIFI_STATE="connected", FAKE_ETH_STATE="connected",
                FAKE_PING_RC="1")
    expect(sandbox.switches() == [], "有线已激活时不应再 up")
    expect(sandbox.counter() is None, "有线已激活时应清空失败计数")


def scenario_wifi_down(root: Path) -> None:
    """WiFi 掉线：立即切有线，不等探测。"""
    sandbox = Scenario(root / "wifi-down")
    sandbox.run(FAKE_WIFI_STATE="disconnected", FAKE_ETH_STATE="disconnected")
    switches = sandbox.switches()
    expect(len(switches) == 1, f"WiFi 掉线应立即切一次有线，实际 {switches}")
    expect(switches[0] == f"up connection up {ETH_CONN} ifname eth0",
           f"切换参数不对：{switches[0]}")
    expect(sandbox.pings() == [], "WiFi 未连接时不应做探测")


def scenario_probe_ok(root: Path) -> None:
    """WiFi 连着且探测通达：清计数，不动有线。"""
    sandbox = Scenario(root / "probe-ok")
    sandbox.state.write_text("2")
    sandbox.run(FAKE_WIFI_STATE="connected", FAKE_ETH_STATE="disconnected",
                FAKE_PING_RC="0",
                FAKE_IP_ROUTE_OUT="default via 192.168.1.1 dev wlan0 proto dhcp")
    expect(sandbox.switches() == [], "探测通达时不应切换")
    expect(sandbox.counter() is None, "探测通达时应清空失败计数")
    pings = sandbox.pings()
    expect(len(pings) == 1, f"每次运行应探测一次，实际 {len(pings)} 次")
    expect("-I wlan0" in pings[0] and "192.168.1.1" in pings[0],
           f"探测应走 WiFi 接口打默认网关：{pings[0]}")


def scenario_probe_falls_back_to_public_dns(root: Path) -> None:
    """没有默认路由时退回 1.1.1.1，避免探测目标为空。"""
    sandbox = Scenario(root / "probe-fallback")
    sandbox.run(FAKE_WIFI_STATE="connected", FAKE_ETH_STATE="disconnected",
                FAKE_PING_RC="0", FAKE_IP_ROUTE_OUT="")
    pings = sandbox.pings()
    expect(len(pings) == 1 and "1.1.1.1" in pings[0],
           f"无默认路由时应探测 1.1.1.1：{pings}")


def scenario_probe_degraded(root: Path) -> None:
    """WiFi 连着但探测连续失败：第 3 次才切，前两次只累计。"""
    sandbox = Scenario(root / "probe-degraded")
    env = {"FAKE_WIFI_STATE": "connected", "FAKE_ETH_STATE": "disconnected",
           "FAKE_PING_RC": "1"}

    sandbox.run(**env)
    expect(sandbox.switches() == [], "第 1 次探测失败不应切换")
    expect(sandbox.counter() == "1", f"第 1 次失败后计数应为 1，实际 {sandbox.counter()}")

    sandbox.run(**env)
    expect(sandbox.switches() == [], "第 2 次探测失败不应切换")
    expect(sandbox.counter() == "2", f"第 2 次失败后计数应为 2，实际 {sandbox.counter()}")

    sandbox.run(**env)
    switches = sandbox.switches()
    expect(len(switches) == 1, f"第 3 次探测失败应切有线，实际 {switches}")
    expect(sandbox.counter() is None, "切换成功后应清空失败计数")
    expect(len(sandbox.pings()) == 3, "每次运行只探测一次")


def scenario_wired_up_failure_keeps_counter(root: Path) -> None:
    """up 失败时保留计数，下一次运行仍会重试而不是回到零。"""
    sandbox = Scenario(root / "wired-up-fails")
    sandbox.state.write_text("2")
    sandbox.run(FAKE_WIFI_STATE="connected", FAKE_ETH_STATE="disconnected",
                FAKE_PING_RC="1", FAKE_NMCLI_UP_RC="4")
    expect(len(sandbox.switches()) == 1, "达到阈值仍应尝试 up 一次")
    expect(sandbox.counter() == "3", f"up 失败后应保留计数，实际 {sandbox.counter()}")


def scenario_mqtt_miss(root: Path) -> None:
    """daemon 报了 MQTT keepalive 丢包：不等 ICMP 探测，立即切。"""
    sandbox = Scenario(root / "mqtt-miss")
    sandbox.mqtt_miss.write_text("1")
    sandbox.run(FAKE_WIFI_STATE="connected", FAKE_ETH_STATE="disconnected",
                FAKE_PING_RC="1")
    expect(len(sandbox.switches()) == 1, "MQTT 丢包标记应立即触发切换")
    expect(not sandbox.mqtt_miss.exists(), "触发后应消费掉丢包标记")
    expect(sandbox.pings() == [], "MQTT 丢包时不应再等 ICMP 探测")
    expect(not sandbox.logger_log.exists() or
           "mqtt keepalive miss" in sandbox.logger_log.read_text(),
           "切换原因应写进日志")


def scenario_no_ethernet_profile(root: Path) -> None:
    """WiFi 掉线但没有有线连接配置：退出 0，不能去动 WiFi。"""
    sandbox = Scenario(root / "no-eth-profile")
    sandbox.run(FAKE_WIFI_STATE="disconnected", FAKE_ETH_STATE="disconnected",
                FAKE_ETH_CONN="")
    expect(sandbox.switches() == [], "没有有线连接配置时不应 up")
    expect(sandbox.counter() is None, "没有有线连接配置时不应写计数")


def scenario_no_nmcli(root: Path) -> None:
    """宿主机没装 NetworkManager：直接退出 0，不能报错刷 journal。"""
    sandbox = Scenario(root / "no-nmcli")
    empty = root / "empty-bin"
    empty.mkdir(parents=True)
    result = subprocess.run(
        [str(SCRIPT)],
        env={"PATH": str(empty), "LC_ALL": "C",
             "ORPI_FAILOVER_STATE": str(sandbox.state)},
        text=True, capture_output=True)
    expect(result.returncode == 0,
           f"缺 nmcli 时应退出 0，实际 {result.returncode}: {result.stderr.strip()}")


def main() -> int:
    expect(SCRIPT.exists(), f"脚本不存在：{SCRIPT}")
    check_deadline_budget()
    with tempfile.TemporaryDirectory(prefix="orpi-failover-") as temp:
        root = Path(temp)
        cases = [
            scenario_wifi_absent,
            scenario_wired_already_up,
            scenario_wifi_down,
            scenario_probe_ok,
            scenario_probe_falls_back_to_public_dns,
            scenario_probe_degraded,
            scenario_wired_up_failure_keeps_counter,
            scenario_mqtt_miss,
            scenario_no_ethernet_profile,
            scenario_no_nmcli,
        ]
        for case in cases:
            try:
                case(root)
            except AssertionError as error:
                print(f"FAIL {case.__name__}: {error}", file=sys.stderr)
                return 1
            print(f"ok   {case.__name__}")
    print("wifi failover: 10 scenarios passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
