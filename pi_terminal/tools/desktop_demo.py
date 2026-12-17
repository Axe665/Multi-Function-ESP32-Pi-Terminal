#!/usr/bin/env python3
"""Persistent desktop debug harness using real signed packages and TCP sockets."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import signal
import secrets
import threading
import package_tool
from mock_module import services
from mock_bridge import MockBridge


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser()
    parser.add_argument('--build', type=Path, default=root / 'build')
    parser.add_argument('--work', type=Path, default=root / '.desktop')
    parser.add_argument('--serve-only', action='store_true', help='Print config and wait for IDE/debugger')
    args, extra = parser.parse_known_args()
    build, work = args.build.resolve(), args.work.resolve()
    binary = build / 'orange_pi_terminal'
    if not binary.is_file():
        parser.error('Build first: bash build_scripts/build_terminal.sh')
    work.mkdir(parents=True, exist_ok=True)
    plugin = work / 'plugin'; plugin.mkdir(exist_ok=True)
    # 模块 80 的插件源：优先仓库里的盆栽假模块（modules/planter-fake，
    # 它自己有 build/libmodule.so + qml/ModulePage.qml）；没构建过才回退到 example 模块。
    # 不再往 build/modules/example 里铺包 —— 那会污染 signed_package_integration 的载荷。
    planter = root.parent / 'modules' / 'planter-fake'
    if (planter / 'manifest.json').is_file() and (planter / 'build' / 'libmodule.so').is_file():
        plugin_source = planter
    else:
        plugin_source = build / 'modules/example'
    plugin_manifest = json.loads((plugin_source / 'manifest.json').read_text())
    library = plugin_manifest.get('library', 'libexample_module.so')
    for name in ('manifest.json', library):
        shutil.copy2(plugin_source / name, plugin / name)
    shutil.copytree(plugin_source / 'qml', plugin / 'qml', dirs_exist_ok=True)
    if not (work / 'keys/private.pem').exists():
        subprocess.run([sys.executable, str(root / 'tools/package_tool.py'), 'keys', str(work / 'keys')], check=True)
        (work / 'keys/private.pem').chmod(0o600)
    _archs = json.loads((plugin / 'manifest.json').read_text())['host_arch']
    arch = 'x86_64' if 'x86_64' in _archs else _archs[0]
    package_tool.build(plugin, work / 'http', work / 'keys/private.pem', arch)
    token = secrets.token_hex(24)
    # §0.8.1：模块业务面是 TLS server，Pi 用 SHA-256 指纹固定，且证书 CN 必须等于 module_id。
    import hashlib
    def module_tls(module_id):
        tls_dir = work / 'tls' / str(module_id)
        tls_dir.mkdir(parents=True, exist_ok=True)
        cert = tls_dir / 'cert.pem'
        key = tls_dir / 'key.pem'
        if not cert.exists():
            subprocess.run(['openssl','req','-x509','-newkey','rsa:2048','-nodes','-days','365',
                            '-keyout',str(key),'-out',str(cert),
                            '-subj',f'/CN={module_id}'], check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        pin = hashlib.sha256(subprocess.check_output(
            ['openssl','x509','-in',str(cert),'-outform','DER'])).hexdigest()
        return cert, key, pin
    tcp_cert, tcp_key, tcp_pin = module_tls(80)
    tcp, http = services(work / 'http', token, tls=(tcp_cert, tcp_key))
    bridge = MockBridge()
    config = dict(python=sys.executable, package_tool=str(root / 'tools/package_tool.py'),
                  public_key=str(work / 'keys/public.pem'), cache=str(work / 'cache'),
                  modules={'80': dict(transport_mode='fixed_hotspot_lan', address='127.0.0.1',
                     port=tcp.server_address[1], token=token,
                     package_url=f'http://127.0.0.1:{http.server_port}', pin_sha256=tcp_pin)})
    extra_services=[]
    timers=[]
    # Existing single-module GUI acceptance uses an exact two-tab browser check.
    # Keep that test fixture single-device; normal desktop launches attach all three.
    diagnostic_ui = any(flag in extra for flag in ('--paint-test','--notification-layout-test','--notification-banner-test','--app-drawer-test'))
    if '--ui-test' not in extra and not diagnostic_ui:
        for module_id,kind in ((129,'environment'),(130,'counter'),(131,'camera')):
            source=build/'modules/test_devices'/kind
            folder=work/kind
            plugin_folder=folder/'plugin'
            plugin_folder.mkdir(parents=True,exist_ok=True)
            for name in ('manifest.json',f'lib{kind}_module.so'):
                shutil.copy2(source/name,plugin_folder/name)
            shutil.copytree(source/'qml',plugin_folder/'qml',dirs_exist_ok=True)
            package_tool.build(plugin_folder,folder/'http',work/'keys/private.pem',arch)
            cert,key,pin=module_tls(module_id)
            device,web=services(folder/'http',token,module_id=module_id,tls=(cert,key))
            extra_services.extend((device,web))
            config['modules'][str(module_id)]=dict(transport_mode='fixed_hotspot_lan',address='127.0.0.1',port=device.server_address[1],token=token,package_url=f'http://127.0.0.1:{web.server_port}',pin_sha256=pin)
        # 血压假数据模块（module_id 201）：复用 example 的 host 库，QML 定时写读数。
        bp_source = root / 'modules/blood_pressure'
        bp_folder = work / 'blood_pressure'
        bp_plugin = bp_folder / 'plugin'
        bp_plugin.mkdir(parents=True, exist_ok=True)
        shutil.copy2(bp_source / 'manifest.json', bp_plugin / 'manifest.json')
        shutil.copy2(build / 'modules/example/libexample_module.so',
                     bp_plugin / 'libexample_module.so')
        shutil.copytree(bp_source / 'qml', bp_plugin / 'qml', dirs_exist_ok=True)
        package_tool.build(bp_plugin, bp_folder / 'http', work / 'keys/private.pem', arch)
        bp_cert, bp_key, bp_pin = module_tls(201)
        bp_device, bp_web = services(bp_folder / 'http', token, module_id=201, tls=(bp_cert, bp_key))
        extra_services.extend((bp_device, bp_web))
        config['modules']['201'] = dict(
            transport_mode='fixed_hotspot_lan', address='127.0.0.1',
            port=bp_device.server_address[1], token=token,
            package_url=f'http://127.0.0.1:{bp_web.server_port}', pin_sha256=bp_pin,
            preinstalled=True)  # 仅带 ORANGE_PI_TEST_PREINSTALLED 的测试构建生效；生产构建忽略该字段

    if '--paint-test' in extra:
        config['modules']={'80':config['modules']['80']}
    config_file = work / 'product.json'
    config_file.write_text(json.dumps(config, indent=2), encoding='utf-8')
    config_file.chmod(0o600)
    command = [str(binary), '--config', str(config_file), '--demo', *extra]
    print('Desktop services ready. Run with your debugger:', flush=True)
    print(' '.join(repr(part) for part in command), flush=True)
    print(f'Control UART: {bridge.path}', flush=True)
    process = None
    def stop(signum, frame):
        if process is not None and process.poll() is None: process.terminate()
        raise KeyboardInterrupt
    signal.signal(signal.SIGTERM, stop)
    try:
        if args.serve_only:
            signal.pause()
        else:
            control_device = "" if diagnostic_ui else bridge.path
            # 桌面演示不碰 /usr/lib：INSTALL_LOCAL=1 让模块根用配置里的 cache，
            # 走 package_tool 直接安装，不再经 pkexec/模块安装 helper。
            process = subprocess.Popen(command, env=dict(os.environ, ORANGE_PI_CONTROL_DEVICE=control_device,
                                                         ORPI_PBR_INSECURE_SKIP="1",
                                                         ORANGE_PI_AUTO_TRUST="1",
                                                         ORANGE_PI_MODULE_INSTALL_LOCAL="1"))
            if '--ui-test' in extra:
                # Send a short startup burst while the test process opens its
                # PTY-backed serial port. Repeated attach for this instance is
                # idempotent; keep retries before plugin/data assertions run.
                bridge.attach_later(0.4)
                for delay in (0.7, 1.0):
                    timer=threading.Timer(delay,bridge.emit)
                    timer.daemon=True;timers.append(timer);timer.start()
            else:
                # 宿主冷启动要 10 s 左右才打开串口；太早发的 attach 会丢。
                # 重复发几次，宿主 attach 是幂等的。
                def attach_all():
                    for module_id, instance in ((80, 'desktop-demo'), (129, 'desktop-environment'),
                                                (130, 'desktop-counter'), (131, 'desktop-camera'),
                                                (201, 'desktop-blood-pressure')):
                        if str(module_id) in config['modules']:
                            bridge.emit(instance=instance, module=module_id)
                for delay in (6.0, 9.0, 12.0):
                    timer = threading.Timer(delay, attach_all)
                    timer.daemon = True
                    timers.append(timer)
                    timer.start()
            for delay,module_id,instance in ((1.2,129,'desktop-environment'),(1.4,130,'desktop-counter'),(1.6,131,'desktop-camera'),(1.8,201,'desktop-blood-pressure')):
                if str(module_id) in config['modules']:
                    timer=threading.Timer(delay,lambda m=module_id,i=instance:bridge.emit(instance=i,module=m))
                    timer.daemon=True;timers.append(timer);timer.start()
            return process.wait()
    except KeyboardInterrupt:
        if process is not None and process.poll() is None:
            process.terminate()
            try: process.wait(timeout=5)
            except subprocess.TimeoutExpired: process.kill(); process.wait()
        return 0
    finally:
        for timer in timers:timer.cancel();timer.join()
        for server in extra_services:server.shutdown();server.server_close()
        tcp.shutdown(); http.shutdown(); tcp.server_close(); http.server_close()
        bridge.close()
    return 0


if __name__ == '__main__':
    sys.exit(main())
