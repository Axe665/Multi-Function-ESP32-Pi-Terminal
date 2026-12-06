#!/usr/bin/env python3
"""生成备份兼容性 fixture（仅开发时运行，不是 CTest 的一部分）。

v1 fixture 是 P1 之前真实文件格式的冻结副本：文件头、PBKDF2 参数、
AES-256-GCM 布局都按当时的 Backup.cpp 固定，用来防止后续修改把 v1 恢复路径写坏。
v2 fixture 故意删掉 records[]，用来验证「缺字段必须在写入 history 之前拒绝」。

依赖：cryptography（module-devkit 的签名工具也用它）。
用法：python3 pi_terminal/tests/fixtures/backup/make_fixture.py
"""
from __future__ import annotations

import json
import struct
from pathlib import Path

from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from cryptography.hazmat.primitives.kdf.pbkdf2 import PBKDF2HMAC

PASSWORD = "v1 fixture password"
USER_ID = "userA"
SALT = bytes(range(16))
NONCE = bytes(range(12))
MAGIC = b"OPTBK001"
# 2100-01-01：固定在未来，fixture 不随运行日期过期。
BUCKET_MS = 4102444800000
HISTORY = [
    {"t": BUCKET_MS, "sum": 42.0, "low": 20.0, "high": 23.5, "count": 2},
]


def seal(version: int, body: dict) -> bytes:
    plaintext = json.dumps(body, separators=(",", ":"), ensure_ascii=False).encode()
    key = PBKDF2HMAC(
        algorithm=hashes.SHA256(), length=32, salt=SALT, iterations=600000
    ).derive(PASSWORD.encode())
    sealed = AESGCM(key).encrypt(NONCE, plaintext, None)
    return MAGIC + struct.pack("<H", version) + SALT + NONCE + sealed


def main() -> None:
    out = Path(__file__).resolve().parent
    v1 = {
        "schema": "orange-pi-backup-v1",
        "user_id": USER_ID,
        "exported_at": BUCKET_MS,
        "history": HISTORY,
    }
    (out / "backup-v1.optbk").write_bytes(seal(1, v1))

    # v2 正常应带 records；这里故意不带，测试必须拒绝且不得先写 history。
    v2 = {
        "schema": "orange-pi-backup-v2",
        "user_id": USER_ID,
        "exported_at": BUCKET_MS,
        "history": HISTORY,
    }
    (out / "backup-v2-missing-records.optbk").write_bytes(seal(2, v2))

    # 完整 v2：history + 一条 module_record，用来验证 v2 的“history 合并、
    # records 替换”矩阵。
    v2_full = {
        "schema": "orange-pi-backup-v2",
        "user_id": USER_ID,
        "exported_at": BUCKET_MS,
        "history": HISTORY,
        "records": [
            {
                "module_id": 83,
                "instance": "bp-1",
                "record": "measurement.blood_pressure",
                "kind": "measurement",
                "schema_version": 1,
                "retention_days": 365,
                "recorded_at": BUCKET_MS,
                "received_at": BUCKET_MS,
                "source": "device.auto",
                "payload": {"systolic": 120, "diastolic": 80},
                "valid": True,
            }
        ],
    }
    (out / "backup-v2.optbk").write_bytes(seal(2, v2_full))

    # 版本 4 的头部：当前程序必须在解密前就拒绝。
    (out / "backup-v4.optbk").write_bytes(seal(4, v2_full))
    print("wrote backup v1/v2/v2-missing-records/v4 fixtures")


if __name__ == "__main__":
    main()
