#!/usr/bin/env python3
"""module-devkit 的本地 mock 联调工具（仅开发机使用，不连接真机）。

边界：
- LAN 路径：真实 TLS 1.2+ 握手 + 证书指纹固定 + CN=module_id 校验，然后在
  回环 TCP 上完成 session_open/session_ready、ping/pong、package_get 分块下载
  与 data 命令/数据事件闭环。它验证的是协议与打包链路，不是 ESP32 射频或 Pi 宿主。
- BLE/双模路径：本文件不做 BlueZ/GATT 模拟；真机 BLE 配对、SMP 加密与
  `0xB1‖challenge` 挑战应答必须由真机验收。构建/签名/协议帧层由 mock 命令
  配合 module_transport_runtime 的主机单测覆盖。
"""
import base64
import binascii
import datetime
import hashlib
import ipaddress
import json
import platform
import socket
import ssl
import struct
import tempfile
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import NameOID

import mock_module


def sha256_hex(data):
    return hashlib.sha256(data).hexdigest()


def normalize_arch(arch):
    if arch in (None, "native"):
        return "aarch64" if platform.machine() in ("aarch64", "arm64") else "x86_64"
    if arch == "arm64":
        return "aarch64"
    return arch


def make_dev_tls_identity(module_id, directory):
    """生成仅用于本地 mock 的自签 P-256 服务端身份。

    与真机 module_transport_identity 的约束一致：证书 CN 必须是十进制
    module_id，宿主用 SHA256(证书 DER) 固定指纹。此证书/密钥只存在于临时
    目录或 gitignore 的开发目录，不得用于生产 Pi。
    """
    directory = Path(directory)
    directory.mkdir(parents=True, exist_ok=True)
    key = ec.generate_private_key(ec.SECP256R1())
    now = datetime.datetime.now(datetime.timezone.utc)
    subject = issuer = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, str(module_id))])
    certificate = (
        x509.CertificateBuilder()
        .subject_name(subject)
        .issuer_name(issuer)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - datetime.timedelta(days=1))
        .not_valid_after(now + datetime.timedelta(days=30))
        .add_extension(
            x509.SubjectAlternativeName([
                x509.DNSName("localhost"),
                x509.IPAddress(ipaddress.ip_address("127.0.0.1")),
            ]),
            critical=False,
        )
        .sign(key, hashes.SHA256())
    )
    cert_path = directory / "mock-cert.pem"
    key_path = directory / "mock-key.pem"
    derivative = serialization.Encoding.DER
    cert_path.write_bytes(certificate.public_bytes(serialization.Encoding.PEM))
    key_path.write_bytes(key.private_bytes(serialization.Encoding.PEM,
                                           serialization.PrivateFormat.PKCS8,
                                           serialization.NoEncryption()))
    key_path.chmod(0o600)
    pin = sha256_hex(certificate.public_bytes(derivative))
    return cert_path, key_path, pin


class MockProtocolError(RuntimeError):
    pass


class PinnedLanSession:
    """按 Pi 宿主协议连接本地 mock LAN 服务，并固定服务端证书指纹。"""

    def __init__(self, host, port, cert_path, expected_pin, module_id,
                 module_instance="devkit-mock", token="", transport_choice="hotspot_lan"):
        self.host = host
        self.port = port
        self.cert_path = Path(cert_path)
        self.expected_pin = expected_pin
        self.module_id = module_id
        self.module_instance = module_instance
        self.token = token
        self.transport_choice = transport_choice
        self.sock = None
        self.raw = None
        self.tx = 0
        self.rx = 0
        self.peer_cert = None
        self.peer_pin = ""

    def connect(self, timeout=10):
        self.raw = socket.create_connection((self.host, self.port), timeout=timeout)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        context.check_hostname = False
        context.verify_mode = ssl.CERT_REQUIRED
        context.load_verify_locations(cafile=str(self.cert_path))
        self.sock = context.wrap_socket(self.raw, server_hostname=None)
        self.sock.settimeout(timeout)
        der = self.sock.getpeercert(binary_form=True)
        if not der:
            raise MockProtocolError("TLS 握手没有拿到服务端证书")
        self.peer_pin = sha256_hex(der)
        if self.peer_pin != self.expected_pin:
            raise MockProtocolError(
                f"TLS 指纹不匹配: expected={self.expected_pin} actual={self.peer_pin}")
        cert = x509.load_der_x509_certificate(der)
        common_name = cert.subject.get_attributes_for_oid(NameOID.COMMON_NAME)
        cn = common_name[0].value if common_name else ""
        if cn != str(self.module_id):
            raise MockProtocolError(
                f"TLS 证书 CN={cn!r} 与 module_id={self.module_id} 不一致")
        self.peer_cert = cert
        return self

    def close(self):
        for item in (self.sock, self.raw):
            if item is not None:
                try:
                    item.close()
                except OSError:
                    pass
        self.sock = None
        self.raw = None

    def __enter__(self):
        return self.connect()

    def __exit__(self, *exc):
        self.close()

    def send_event(self, event, **body):
        if self.sock is None:
            raise MockProtocolError("会话尚未连接")
        self.tx += 1
        envelope = dict(event=event, module_id=self.module_id,
                        module_instance=self.module_instance,
                        seq=self.tx, version=1, **body)
        data = json.dumps(envelope, separators=(",", ":")).encode()
        block = data + struct.pack("<I", binascii.crc32(data))
        self.sock.sendall(struct.pack(">I", len(block)) + block)

    def _recv_exact(self, size):
        chunks = []
        remaining = size
        while remaining > 0:
            chunk = self.sock.recv(remaining)
            if not chunk:
                raise MockProtocolError("mock 服务在读取帧时关闭了连接")
            chunks.append(chunk)
            remaining -= len(chunk)
        return b"".join(chunks)

    def recv_event(self):
        if self.sock is None:
            raise MockProtocolError("会话尚未连接")
        header = self._recv_exact(4)
        length = struct.unpack(">I", header)[0]
        if length < 4 or length > 1048576:
            raise MockProtocolError(f"帧长度非法: {length}")
        block = self._recv_exact(length)
        if struct.pack("<I", binascii.crc32(block[:-4])) != block[-4:]:
            raise MockProtocolError("帧 CRC32 校验失败")
        event = json.loads(block[:-4])
        if event.get("module_id") != self.module_id:
            raise MockProtocolError("module_id 不匹配")
        if event.get("module_instance") != self.module_instance:
            raise MockProtocolError("module_instance 不匹配")
        if event.get("version") != 1:
            raise MockProtocolError("协议 version 不是 1")
        seq = event.get("seq")
        if not isinstance(seq, int) or seq < 1:
            raise MockProtocolError("协议 seq 非法")
        if seq <= self.rx:
            raise MockProtocolError("协议 seq 回退/重放")
        self.rx = seq
        return event

    def recv_until(self, event_name, limit=50):
        for _ in range(limit):
            event = self.recv_event()
            if event.get("event") == event_name:
                return event
        raise MockProtocolError(f"等待事件 {event_name} 超时（{limit} 帧内未收到）")

    def open_session(self):
        self.send_event("session_open", token=self.token,
                        transport_choice=self.transport_choice)
        ready = self.recv_until("session_ready")
        if ready.get("token") != self.token:
            raise MockProtocolError("session_ready 返回的 token 不匹配")
        selected = ready.get("selected_transport")
        if selected and selected != self.transport_choice:
            raise MockProtocolError("session_ready selected_transport 不匹配")
        return ready

    def ping(self):
        self.send_event("ping")
        return self.recv_until("pong")

    def download_file(self, file_name, expected, chunk_size=512):
        """按 package_get/package_chunk 协议分块下载，返回完整字节。"""
        output = bytearray()
        offset = 0
        total = None
        transfer_id = f"devkit-{file_name}"
        while total is None or offset < total:
            length = min(chunk_size, 512)
            self.send_event("package_get", transfer_id=transfer_id, file=file_name,
                            offset=offset, length=length)
            chunk_event = self.recv_until("package_chunk")
            if chunk_event.get("transfer_id") != transfer_id:
                raise MockProtocolError("package_chunk transfer_id 不匹配")
            if chunk_event.get("file") != file_name:
                raise MockProtocolError("package_chunk file 不匹配")
            if chunk_event.get("offset") != offset:
                raise MockProtocolError("package_chunk offset 不匹配")
            total = chunk_event.get("total")
            if not isinstance(total, int) or total < 0:
                raise MockProtocolError("package_chunk total 非法")
            payload = base64.b64decode(chunk_event.get("payload", ""), validate=True)
            if not payload:
                raise MockProtocolError("package_chunk 返回空块")
            output.extend(payload)
            offset += len(payload)
            if offset > total:
                raise MockProtocolError("package_chunk 超过 total")
        if offset != total:
            raise MockProtocolError("package_chunk 未收完整")
        if bytes(output) != expected:
            raise MockProtocolError(f"{file_name} 下载内容与本地签名包不一致")
        return bytes(output)

    def send_data_command(self, command):
        payload = base64.b64encode(json.dumps(command, separators=(",", ":")).encode()).decode()
        self.send_event("data", payload=payload)
        event = self.recv_until("data")
        decoded = base64.b64decode(event.get("payload", ""), validate=True)
        return json.loads(decoded)

    def close_session(self):
        self.send_event("session_close")
        ack = self.recv_until("disconnect_ack")
        if ack.get("accepted") is not True:
            raise MockProtocolError("mock 未确认 session_close")
        return ack


def run_lan_loopback(package_dir, *, module_id, token, arch=None, public_key=None,
                     package_verifier=None):
    """在回环上启动 mock 设备并跑完 LAN/TLS 闭环。

    返回检查结果字典；任何协议/指纹/包内容问题都抛异常，不静默通过。
    """
    package_dir = Path(package_dir).resolve()
    arch = normalize_arch(arch)
    for name in ("package.json", "package.tar.zst"):
        if not (package_dir / name).is_file():
            raise MockProtocolError(f"缺少签名包文件: {package_dir / name}")
    checks = []
    descriptor = None
    if public_key:
        if package_verifier is None:
            from package_tool import verify_package as package_verifier
        descriptor = package_verifier(package_dir, public_key, module_id, arch)
        checks.append("package-signature")
    with tempfile.TemporaryDirectory(prefix="devkit-mock-") as temp:
        cert_path, key_path, pin = make_dev_tls_identity(module_id, temp)
        tcp, http = mock_module.services(str(package_dir), token, 0, 0, module_id,
                                         tls=(cert_path, key_path))
        try:
            host, port = tcp.server_address[0], tcp.server_address[1]
            with PinnedLanSession(host, port, cert_path, pin, module_id,
                                  token=token, transport_choice="hotspot_lan") as session:
                session.open_session()
                checks.append("tls-pin+cn+session_open+session_ready")
                session.ping()
                checks.append("ping+pong")
                package_bytes = session.download_file(
                    "package.json", (package_dir / "package.json").read_bytes())
                archive_bytes = session.download_file(
                    "package.tar.zst", (package_dir / "package.tar.zst").read_bytes())
                declared = json.loads(package_bytes).get("descriptor", {}).get("sha256")
                if declared != sha256_hex(archive_bytes):
                    raise MockProtocolError("下载的 package.json 描述符 sha256 与 package.tar.zst 不一致")
                checks.append("package_get+package_chunk(package.json+package.tar.zst)")
                response = session.send_data_command({"command": "start"})
                if "value" not in response and "value_a" not in response:
                    raise MockProtocolError(f"data 命令响应缺少演示字段: {response}")
                checks.append("data-command+data-event")
                session.close_session()
                checks.append("session_close+disconnect_ack")
        finally:
            for server in (tcp, http):
                try:
                    server.shutdown()
                    server.server_close()
                except OSError:
                    pass
    return {"pin": pin, "checks": checks, "descriptor": descriptor}
