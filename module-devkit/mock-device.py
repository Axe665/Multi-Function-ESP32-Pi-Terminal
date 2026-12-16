#!/usr/bin/env python3
"""Run the repository's loopback module transport without hardware.

默认是明文回环（仅联调用）；加 `--tls` 时生成一次性自签 P-256 身份
（CN=module_id）并要求客户端做 TLS + 证书指纹固定。`--self-check` 会启动
内嵌 mock 并跑完 LAN/TLS + session_open/package_get/data 闭环后退出，
不连接任何真机，也不模拟真实 BLE/BlueZ。
"""
import argparse
import sys
import tempfile
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT / "tools"))
from mock_module import services  # noqa: E402
import mock_client  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", help="directory containing package.json and package.tar.zst")
    parser.add_argument("--module-id", type=int, default=80)
    parser.add_argument("--token", default="desktop-test-only")
    parser.add_argument("--tcp-port", type=int, default=4580)
    parser.add_argument("--http-port", type=int, default=4581)
    parser.add_argument("--tls", action="store_true",
                        help="使用 TLS 1.2+ 与本机自签身份（仅开发/联调）")
    parser.add_argument("--tls-dir",
                        help="存放一次性自签证书/私钥的目录（默认临时目录，退出删除）")
    parser.add_argument("--self-check", action="store_true",
                        help="启动临时回环并跑完 LAN/TLS 闭环后退出")
    parser.add_argument("--public-key", help="--self-check 时用于本地验签的公钥")
    parser.add_argument("--arch", default="native", help="--self-check 时包的目标架构")
    args = parser.parse_args()

    if args.self_check:
        result = mock_client.run_lan_loopback(
            args.folder, module_id=args.module_id, token=args.token, arch=args.arch,
            public_key=args.public_key)
        print(f"TLS pin_sha256={result['pin']}")
        print("PASS: " + ", ".join(result["checks"]), flush=True)
        return

    tls = None
    temp = None
    if args.tls:
        if args.tls_dir:
            directory = Path(args.tls_dir)
        else:
            temp = tempfile.TemporaryDirectory(prefix="devkit-mock-tls-")
            directory = Path(temp.name)
        cert_path, key_path, pin = mock_client.make_dev_tls_identity(args.module_id, directory)
        tls = (cert_path, key_path)
        print(f"TLS pin_sha256={pin}", flush=True)

    tcp, http = services(args.folder, args.token, args.tcp_port, args.http_port,
                         args.module_id, tls=tls)
    print(f"TCP {tcp.server_address} HTTP {http.server_address}"
          + (" (TLS)" if tls else " (plaintext loopback)"), flush=True)
    try:
        threading.Event().wait()
    except KeyboardInterrupt:
        pass
    finally:
        for server in (tcp, http):
            try:
                server.shutdown()
                server.server_close()
            except OSError:
                pass
        if temp is not None:
            temp.cleanup()


if __name__ == "__main__":
    main()
