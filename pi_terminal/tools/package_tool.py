#!/usr/bin/env python3
"""Signed, bounded plugin packages. Runs outside the GUI process; no code is loaded here."""
import argparse
import base64
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import socket
import subprocess
import tarfile
import tempfile
import time
import urllib.error
import urllib.request
from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

LIMIT = 32 * 1024 * 1024
CACHE_LIMIT = 256 * 1024 * 1024
def canonical(obj):
    return json.dumps(obj, sort_keys=True, separators=(',', ':'), ensure_ascii=False).encode()
def sha(data):
    return hashlib.sha256(data).hexdigest()
def safe(name):
    p = PurePosixPath(name)
    if not name or p.is_absolute() or '..' in p.parts or '\\' in name or str(p) != name:
        raise ValueError('unsafe path: ' + name)
    return p

# A-1/A-2/A-3：与宿主 DataSchema.cpp::parseManifest 等价的 data_schema 校验。
# 改这里必须同步：module-devkit/module_devkit.py、module-devkit/tools/package_tool.py
# 与 pi_terminal/src/core/DataSchema.cpp。
RECORD_NAME_RE = re.compile(r"^[a-z][a-z0-9_]*\.[a-z][a-z0-9_]*$")
FIELD_NAME_RE = re.compile(r"^[a-z][a-z0-9_]*$")
# kv 键比字段名宽松：允许大小写、下划线、连字符、点。口径与宿主
# DataSchema::kvKeyIsValid / ModuleDataApi::keyIsValid 和 contracts 的 $defs/kvKey 一致。
KV_KEY_RE = re.compile(r"^[A-Za-z0-9_.-]{1,64}$")
KINDS = ("sample", "measurement", "reading", "event")
FIELD_TYPES = ("int", "double", "bool", "string", "enum")
RESERVED_FIELDS = ("valid", "recorded_at", "source", "invalid_reason")
SCHEMA_TOP_KEYS = ("version", "records", "kv_keys", "attachments")
RECORD_KEYS = ("kind", "label", "retention_days", "fields", "summary", "stale_after")
SUMMARY_KEYS = ("fields", "format")
FIELD_KEYS = ("type", "unit", "min", "max", "required", "enum", "label", "description")

def _is_int(value):
    return isinstance(value, int) and not isinstance(value, bool)

def _enum_value_matches(field_type, value):
    if field_type == "int":
        return _is_int(value)
    if field_type == "double":
        return isinstance(value, (int, float)) and not isinstance(value, bool)
    if field_type == "bool":
        return isinstance(value, bool)
    if field_type == "string":
        return isinstance(value, str)
    return isinstance(value, (str, int, float, bool))

def validate_data_schema(schema):
    if not isinstance(schema, dict):
        return "MANIFEST_SCHEMA_MISSING: data_schema must be an object"
    for key in schema:
        if key not in SCHEMA_TOP_KEYS:
            return "data_schema unknown key: " + key
    if not _is_int(schema.get("version")) or schema.get("version") != 1:
        return "UNSUPPORTED_VERSION: data_schema.version must be 1"
    attachments = schema.get("attachments")
    if attachments is not None and not isinstance(attachments, bool):
        return "data_schema.attachments must be bool"
    records = schema.get("records")
    if not isinstance(records, dict) or not records:
        return "data_schema.records must be a non-empty object"
    if len(records) > 128:
        return "data_schema.records exceeds 128 entries"
    for name, record in records.items():
        if not isinstance(name, str) or not RECORD_NAME_RE.fullmatch(name):
            return "invalid record name: " + str(name)
        if not isinstance(record, dict):
            return name + ": record must be an object"
        for key in record:
            if key not in RECORD_KEYS:
                return name + ": unknown record key: " + key
        kind = record.get("kind")
        if kind not in KINDS:
            return name + ": kind must be " + "/".join(KINDS)
        if name.split(".", 1)[0] != kind:
            return name + ": kind must match record prefix"
        if "label" in record:
            label = record["label"]
            if not isinstance(label, str) or not label or len(label) > 64:
                return name + ": label must be a non-empty string <=64 chars"
        if "retention_days" in record:
            retention = record["retention_days"]
            if not _is_int(retention) or not 1 <= retention <= 3650:
                return name + ": retention_days must be 1..3650"
        # summary：助手页「已连接模块」那一行的数据胶囊。少了它宿主不会报错，
        # 只是永远只显示状态词，所以这里的校验口径要与 DataSchema.cpp 一致。
        if "stale_after" in record:
            stale = record["stale_after"]
            if not _is_int(stale) or not 30 <= stale <= 86400:
                return name + ": stale_after must be 30..86400 seconds"
        fields = record.get("fields")
        if not isinstance(fields, dict) or not fields:
            return name + ": fields must be a non-empty object"
        if "summary" in record:
            entries = record["summary"]
            if isinstance(entries, dict):
                entries = [entries]
            if not isinstance(entries, list) or not 1 <= len(entries) <= 3:
                return name + ": summary needs 1..3 entries"
            for index, entry in enumerate(entries):
                prefix = "%s.summary[%d]" % (name, index)
                if not isinstance(entry, dict):
                    return prefix + ": entry must be an object"
                for key in entry:
                    if key not in SUMMARY_KEYS:
                        return prefix + ": unknown key: " + str(key)
                capsule_fields = entry.get("fields")
                if not isinstance(capsule_fields, list) or not 1 <= len(capsule_fields) <= 8:
                    return prefix + ": fields must be 1..8 names"
                for field_name in capsule_fields:
                    if field_name not in fields:
                        return prefix + ": undeclared field: " + str(field_name)
                if "format" in entry:
                    fmt = entry["format"]
                    if not isinstance(fmt, str) or not fmt or len(fmt) > 120:
                        return prefix + ": format must be a non-empty string <=120"
        if len(fields) > 64:
            return name + ": too many fields"
        for field_name, field in fields.items():
            prefix = name + "." + str(field_name)
            if not isinstance(field_name, str) or len(field_name) > 64 \
                    or not FIELD_NAME_RE.fullmatch(field_name):
                return prefix + ": invalid field name"
            if field_name in RESERVED_FIELDS:
                return "SCHEMA_RESERVED_FIELD: " + prefix + " is host-reserved"
            if not isinstance(field, dict):
                return prefix + ": field must be an object"
            for key in field:
                if key not in FIELD_KEYS:
                    return prefix + ": unknown field key: " + key
            field_type = field.get("type")
            if field_type not in FIELD_TYPES:
                return prefix + ": invalid type"
            if "required" in field and not isinstance(field["required"], bool):
                return prefix + ": required must be bool"
            if "unit" in field:
                unit = field["unit"]
                if not isinstance(unit, str) or not unit or len(unit) > 32:
                    return prefix + ": invalid unit"
            has_min, has_max = "min" in field, "max" in field
            for edge in ("min", "max"):
                if edge in field:
                    edge_value = field[edge]
                    if not isinstance(edge_value, (int, float)) or isinstance(edge_value, bool):
                        return prefix + ": " + edge + " must be numeric"
            if has_min and has_max and field["min"] > field["max"]:
                return prefix + ": min > max"
            if field_type in ("bool", "string", "enum") and (has_min or has_max):
                return prefix + ": min/max only apply to int/double"
            enum_values = field.get("enum")
            if enum_values is not None:
                if not isinstance(enum_values, list) or not 1 <= len(enum_values) <= 64:
                    return prefix + ": enum must be a 1..64 item array"
                seen = set()
                for item in enum_values:
                    if not _enum_value_matches(field_type, item):
                        return prefix + ": enum value type mismatch"
                    marker = json.dumps(item, ensure_ascii=False, sort_keys=True)
                    if marker in seen:
                        return prefix + ": duplicate enum value"
                    seen.add(marker)
            elif field_type == "enum":
                return prefix + ": type=enum requires enum"
    if "kv_keys" in schema:
        kv_keys = schema["kv_keys"]
        if not isinstance(kv_keys, list) or len(kv_keys) > 64:
            return "kv_keys must be an array of at most 64 keys"
        seen = set()
        for item in kv_keys:
            if not isinstance(item, str) or not KV_KEY_RE.fullmatch(item):
                return "invalid kv_keys entry"
            if item in seen:
                return "duplicate kv_keys entry: " + item
            seen.add(item)
    return None

class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args):
        raise ValueError('redirects are not allowed')
def download(url, limit):
    if not url.startswith(('http://', 'https://')):
        raise ValueError('expected HTTP(S) package endpoint')
    last_error = None
    for attempt in range(10):
        try:
            with urllib.request.build_opener(NoRedirect).open(url, timeout=2) as response:
                data = response.read(limit + 1)
            if len(data) > limit:
                raise ValueError('download exceeds limit')
            return data
        except urllib.error.HTTPError as error:
            # A module may still be associating to the AP. Retry transient
            # server failures only; redirects and client errors stay rejected.
            if error.code < 500:
                raise
            last_error = error
        except (urllib.error.URLError, TimeoutError, socket.timeout, ConnectionError) as error:
            last_error = error
        if attempt < 9:
            time.sleep(min(5.0, 0.5 * (2 ** attempt)))
    raise ValueError(f'HTTP package download failed after 10 bounded attempts: {last_error}')
def validate_tree(folder, desc):
    actual = set()
    for p in folder.rglob('*'):
        if p.is_symlink(): raise ValueError('symlink in cache')
        if p.is_file():
            relative = p.relative_to(folder).as_posix(); actual.add(relative)
            if sha(p.read_bytes()) != desc['files'].get(relative): raise ValueError('cache content mismatch')
    if actual != set(desc['files']): raise ValueError('file set mismatch')
    manifest = json.loads((folder / 'manifest.json').read_bytes())
    if manifest['module_id'] != desc['module_id'] or manifest['abi_version'] != 1 or desc['arch'] not in manifest['host_arch']:
        raise ValueError('manifest incompatible')
    if any(manifest.get(field) != desc.get(field) for field in ('package_id', 'package_version')):
        raise ValueError('package identity/version mismatch')
    if manifest.get('qt_major') != 6 or manifest.get('unload_contract') != 'synchronous-stop-v1':
        raise ValueError('Qt or lifecycle contract mismatch')
    if manifest.get('platform_api') != 2 or not _is_int(manifest.get('min_host_api')) \
            or not 1 <= manifest.get('min_host_api') <= 3:
        raise ValueError('platform API v3 manifest required')
    # A-2：与宿主 ModuleManager::verifyManifest 对齐；devkit 通过而宿主拒载
    # 的路径必须先在这里被拦下。
    for field in ('control_protocol', 'data_protocol'):
        value = manifest.get(field)
        if not isinstance(value, str) or not value.strip() or len(value) > 64:
            raise ValueError('MANIFEST_PROTOCOL_MISSING: control_protocol/data_protocol '
                             'must be non-empty and <=64 chars')
    max_payload = manifest.get('max_payload')
    if not _is_int(max_payload) or not 1 <= max_payload <= 65536:
        raise ValueError('MANIFEST_MAX_PAYLOAD_INVALID: max_payload must be 1..65536')
    capabilities = manifest.get('capabilities')
    if not isinstance(capabilities, list) or len(capabilities) > 32 or any(
            not isinstance(item, str) or not item.strip() or len(item) > 64
            for item in capabilities):
        raise ValueError('MANIFEST_CAPABILITIES_INVALID: capabilities must be '
                         '<=32 non-empty strings of <=64 chars')
    schema = manifest.get('data_schema')
    if not isinstance(schema, dict):
        raise ValueError('MANIFEST_SCHEMA_MISSING: data_schema v1 required; '
                         '旧模块请用 module_devkit.py schema init 生成后重新打包')
    # A-1/A-3：与宿主同构的深校验（含保留字段名 SCHEMA_RESERVED_FIELD）。
    error = validate_data_schema(schema)
    if error:
        raise ValueError(error)
    for key in ('library', 'qml_page'):
        if str(safe(manifest[key])) not in actual: raise ValueError('missing plugin entry')
    # Reject architecture mismatch before dlopen.
    elf = (folder / manifest['library']).read_bytes()[:20]
    machine = {'x86_64': 62, 'aarch64': 183}[desc['arch']]
    if elf[:6] != b'\x7fELF\x02\x01' or int.from_bytes(elf[18:20], 'little') != machine:
        raise ValueError('ELF architecture mismatch')
    return manifest
def verify_descriptor(data, key, module, arch):
    envelope = json.loads(data)
    desc = envelope['descriptor']
    public = serialization.load_pem_public_key(Path(key).read_bytes())
    public.verify(base64.b64decode(envelope['signature'], validate=True), canonical(desc))
    if desc['module_id'] != module or desc['arch'] != arch or desc['abi_version'] != 1:
        raise ValueError('descriptor incompatible')
    for field in ('package_id', 'package_version'):
        if not isinstance(desc.get(field), str) or not 1 <= len(desc[field]) <= 128:
            raise ValueError('missing/invalid ' + field)
    if not 0 < desc['size'] <= LIMIT or not 0 < len(desc['files']) <= 1024:
        raise ValueError('package limits exceeded')
    if len(desc['sha256']) != 64 or any(c not in '0123456789abcdef' for c in desc['sha256']):
        raise ValueError('invalid hash')
    for name in desc['files']: safe(name)
    return desc
def install(url, key, cache, module, arch, fetch=None):
    fetch = fetch or (lambda name, limit: download(url.rstrip('/') + '/' + name, limit))
    descriptor_data = fetch('package.json', 262144)
    desc = verify_descriptor(descriptor_data, key, module, arch)
    cache = Path(cache); cache.mkdir(parents=True, exist_ok=True)
    # Keep the cache bounded so repeated signed updates cannot exhaust storage.
    entries = [p for p in cache.iterdir() if p.is_dir() and not p.name.startswith('.incoming-')]
    total = sum(sum(f.stat().st_size for f in p.rglob('*') if f.is_file()) for p in entries)
    for old in sorted(entries, key=lambda p: p.stat().st_atime):
        if total <= CACHE_LIMIT: break
        size = sum(f.stat().st_size for f in old.rglob('*') if f.is_file())
        shutil.rmtree(old, ignore_errors=True); total -= size
    target = cache / desc['sha256']
    sidecar = cache / (desc['sha256'] + '.package.json')
    if not sidecar.exists(): sidecar.write_bytes(descriptor_data)
    if target.exists():
        validate_tree(target, desc)
        return target
    data = fetch('package.tar.zst', desc['size'])
    if len(data) != desc['size'] or sha(data) != desc['sha256']: raise ValueError('package hash/size mismatch')
    with tempfile.TemporaryDirectory(prefix='.incoming-', dir=cache) as temp:
        temp = Path(temp); compressed = temp / 'archive.zst'; compressed.write_bytes(data)
        folder = temp / 'plugin'; folder.mkdir()
        proc = subprocess.Popen(['zstd', '-dc', str(compressed)], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        try:
            seen = set(); total = 0
            with tarfile.open(fileobj=proc.stdout, mode='r|') as tar:
                for member in tar:
                    safe(member.name)
                    if not member.isfile() or member.name in seen or member.name not in desc['files']:
                        raise ValueError('unexpected/duplicate/non-regular archive entry')
                    seen.add(member.name); total += member.size
                    if total > LIMIT or member.size < 0: raise ValueError('expanded package exceeds limit')
                    p = folder / member.name; p.parent.mkdir(parents=True, exist_ok=True)
                    with tar.extractfile(member) as src, p.open('xb') as dst:
                        shutil.copyfileobj(src, dst, 65536)
            # Drain any remaining decompressed bytes with an independent upper bound.
            remaining = LIMIT
            while chunk := proc.stdout.read(65536):
                remaining -= len(chunk)
                if remaining < 0: raise ValueError('trailing decompressed data exceeds limit')
            if proc.wait(timeout=5): raise ValueError('zstd failure')
        finally:
            if proc.poll() is None: proc.kill(); proc.wait()
            proc.stdout.close()
        validate_tree(folder, desc)
        try: os.rename(folder, target)
        except OSError:
            # Another session may have atomically installed the identical package.
            if not target.is_dir(): raise
            validate_tree(target, desc)
    return target
def local_fetch(folder):
    def fetch(name, limit):
        with (Path(folder) / name).open('rb') as stream: data = stream.read(limit + 1)
        if len(data) > limit: raise ValueError('local file exceeds limit')
        return data
    return fetch
def verify_package(folder, key, module, arch):
    """完全离线验签：描述符签名、包摘要/大小、zstd 解包、逐文件摘要、
    manifest/data_schema 与 ELF 架构全部检查通过才返回描述符。
    不写安装目录，解包只在临时目录进行。"""
    folder = Path(folder)
    fetch = local_fetch(folder)
    descriptor_data = fetch('package.json', 262144)
    desc = verify_descriptor(descriptor_data, key, module, arch)
    with tempfile.TemporaryDirectory(prefix='orpi-verify-') as cache:
        target = install('', key, cache, module, arch, fetch)
        validate_tree(target, desc)
    return desc
def build(folder, output, key, arch):
    folder, output = Path(folder), Path(output); output.mkdir(parents=True, exist_ok=True)
    manifest = json.loads((folder / 'manifest.json').read_bytes())
    files = {}
    stream = io.BytesIO()
    with tarfile.open(fileobj=stream, mode='w') as tar:
        for p in sorted(folder.rglob('*')):
            if p.is_symlink(): raise ValueError('symlink source')
            if p.is_file():
                name = p.relative_to(folder).as_posix(); safe(name)
                files[name] = sha(p.read_bytes()); tar.add(p, arcname=name, recursive=False)
    data = subprocess.run(['zstd', '-q', '-c'], input=stream.getvalue(), stdout=subprocess.PIPE, check=True).stdout
    desc = dict(module_id=manifest['module_id'], package_id=manifest['package_id'], package_version=manifest['package_version'], abi_version=1, arch=arch, size=len(data), sha256=sha(data), files=files)
    private = serialization.load_pem_private_key(Path(key).read_bytes(), password=None)
    output.joinpath('package.tar.zst').write_bytes(data)
    output.joinpath('package.json').write_bytes(canonical(dict(descriptor=desc, signature=base64.b64encode(private.sign(canonical(desc))).decode())))
def main():
    parser = argparse.ArgumentParser(); sub = parser.add_subparsers(dest='command', required=True)
    keys = sub.add_parser('keys'); keys.add_argument('directory')
    pack = sub.add_parser('build'); pack.add_argument('folder'); pack.add_argument('output'); pack.add_argument('key'); pack.add_argument('arch')
    check = sub.add_parser('install'); check.add_argument('url'); check.add_argument('key'); check.add_argument('cache'); check.add_argument('module', type=int); check.add_argument('arch')
    local = sub.add_parser('install-local'); local.add_argument('folder'); local.add_argument('key'); local.add_argument('cache'); local.add_argument('module', type=int); local.add_argument('arch')
    metadata = sub.add_parser('verify-metadata'); metadata.add_argument('folder'); metadata.add_argument('key'); metadata.add_argument('module', type=int); metadata.add_argument('arch')
    verify = sub.add_parser('verify'); verify.add_argument('folder'); verify.add_argument('key'); verify.add_argument('module', type=int); verify.add_argument('arch')
    args = parser.parse_args()
    if args.command != 'keys' and getattr(args, 'arch', None) == 'arm64': args.arch = 'aarch64'
    if args.command == 'keys':
        path = Path(args.directory); path.mkdir(parents=True, exist_ok=True)
        key = Ed25519PrivateKey.generate()
        with os.fdopen(os.open(path / 'private.pem', os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), 'wb') as f:
            f.write(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))
        with (path / 'public.pem').open('xb') as f:
            f.write(key.public_key().public_bytes(serialization.Encoding.PEM, serialization.PublicFormat.SubjectPublicKeyInfo))
    elif args.command == 'build': build(args.folder, args.output, args.key, args.arch)
    elif args.command == 'verify-metadata': print(json.dumps(verify_descriptor(local_fetch(args.folder)('package.json', 262144), args.key, args.module, args.arch)))
    elif args.command == 'verify': print(json.dumps(verify_package(args.folder, args.key, args.module, args.arch)))
    elif args.command == 'install-local': print(install('', args.key, args.cache, args.module, args.arch, local_fetch(args.folder)))
    else: print(install(args.url, args.key, args.cache, args.module, args.arch))
if __name__ == '__main__':
    main()
