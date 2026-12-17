#!/usr/bin/env python3
"""无头终端（A64-DB-2G / Rock64）的 mock_bridge_multi 部署入口。

方案 §13.1：两台无头机不接真实桥板，用 tools/mock_bridge_multi.py 的
MultiSlotBridge 顶替，headless 进程通过 --bridge-device 打开同一个 PTY。
PBR1 帧、HostEventDetector、ModuleManager 都是真实链路，只有物理桥板是假的。

与 tools/desktop_demo.py 的区别：那边是桌面演示（会起完整 QML），这里只给
headless 用，所以只暴露"PTY 路径 + 槽位"两个参数，不碰包/证书/网络。

用法（systemd 单元会通过 orpi-headless-mock.sh 调起）：
    python3 orpi-headless-mock-bridge.py --pty-file /run/orpi-headless/bridge.pty \
        --slots 80:planter-a,83:bp-a
"""
import argparse
import os
import signal
import sys
import time


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument('--pty-file', required=True,
                        help='把 PTY 从属端路径写到这里（headless 读取后打开）')
    parser.add_argument('--slots', default='80:planter-a,83:bp-a',
                        help='<module_id>:<instance>，逗号分隔（默认盆栽 80 + 血压 83）')
    parser.add_argument('--battery', type=int, default=82,
                        help='周期上报的电池百分比；-1 表示不上报遥测')
    parser.add_argument('--battery-period', type=float, default=5.0)
    args = parser.parse_args()

    # 部署后 mock_bridge_multi.py 与本脚本同目录（/opt/orange-pi-terminal/lib/orange-pi-terminal/tools）。
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from mock_bridge_multi import MultiSlotBridge

    bridge = MultiSlotBridge()

    # 先写临时文件再 rename：headless 侧只认"出现且非空"的路径文件，
    # 不会读到写了一半的内容。
    tmp = args.pty_file + '.tmp'
    os.makedirs(os.path.dirname(args.pty_file) or '.', exist_ok=True)
    with open(tmp, 'w', encoding='utf-8') as handle:
        handle.write(bridge.path)
    os.replace(tmp, args.pty_file)

    for index, spec in enumerate(part for part in args.slots.split(',') if part.strip()):
        module_id, _, instance = spec.partition(':')
        bridge.attach(index, int(module_id), instance or 'slot-%d' % index)
        print('[mock-bridge] attach slot=%d module=%s instance=%s'
              % (index, module_id, instance or 'slot-%d' % index), flush=True)
    if args.battery >= 0:
        bridge.set_battery(args.battery, period=args.battery_period)

    stopping = False

    def stop(*_unused):
        nonlocal stopping
        stopping = True

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    print('[mock-bridge] pty=%s，等待 SIGTERM' % bridge.path, flush=True)
    while not stopping:
        time.sleep(0.5)

    bridge.close()
    try:
        os.unlink(args.pty_file)
    except OSError:
        pass
    return 0


if __name__ == '__main__':
    sys.exit(main())
