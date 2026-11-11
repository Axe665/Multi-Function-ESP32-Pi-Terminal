#!/usr/bin/env python3
"""PBR1 USB/UART simulator backed by a real Linux pseudo-terminal."""
import binascii
import json
import os
import pty
import struct
import threading
import time


def frame(event, sequence=1):
    payload = json.dumps(event, separators=(',', ':')).encode()
    body = struct.pack('<BBIH', 1, 1, sequence, len(payload)) + payload
    return b'PBR1' + body + struct.pack('<H', binascii.crc_hqx(body, 0xffff))


class MockBridge:
    def __init__(self):
        self.master, self.slave = pty.openpty()
        self.path = os.ttyname(self.slave)
        self.sequence = 0
        self.attached = set()
        self.lock = threading.Lock()
        self.timer = None

    def emit(self, event='attach', instance='desktop-demo', module=80):
        with self.lock:
            # 同一实例只 attach 一次：worker 对已 attach 的实例会返回
            # ATTACH_REJECTED，重复发反而把模块打成 error。
            if event == 'attach' and instance in self.attached:
                return
            if event == 'attach':
                self.attached.add(instance)
            self.sequence += 1
            # p0-control-v1 attach 必须带完整身份字段，否则 HostEventDetector
            # 的 PbrControl::validate 会静默拒绝（T-07 之后不再有 legacy 分支）。
            payload = dict(
                schema='p0-control-v1',
                event=event,
                bridge_id='mock-bridge-1',
                key_id='01',
                boot_id='00' * 16,
                session_id='11' * 16,
                uptime_ms=int(time.time() * 1000) % 10**9,
                module_id=module,
                module_instance=instance,
                slot_id=0,
                binding_generation='22' * 16,
                ttl_ms=3000,
                event_id=self.sequence,
            )
            if event == 'attach':
                payload['module_config'] = {'schema': 'module-transport-v1',
                                            'transport_mode': 'fixed_hotspot_lan',
                                            'package_transport': 'data'}
            os.write(self.master, frame(payload, self.sequence))

    def attach_later(self, seconds=1):
        self.timer = threading.Timer(seconds, self.emit)
        self.timer.daemon = True
        self.timer.start()

    def close(self):
        if self.timer:
            self.timer.cancel(); self.timer.join()
        os.close(self.master); os.close(self.slave)
