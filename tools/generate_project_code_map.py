#!/usr/bin/env python3
"""Generate a complete first-party source inventory and architecture map."""

from datetime import datetime
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / "docs" / "project-code-map.md"
CODE_SUFFIXES = {
    ".c", ".cc", ".cpp", ".h", ".hh", ".hpp", ".ino", ".js", ".mjs",
    ".cjs", ".ts", ".tsx", ".jsx", ".vue", ".qml", ".py", ".sh", ".bash",
    ".cmake", ".html", ".css", ".rs",
}
ROOTS = (
    "build_scripts", "docs", "hardware", "module-devkit", "modules", "pi_terminal",
    "projects", "third_party", "tools", "esp",
)
SKIP_PARTS = {".git", "node_modules", "__pycache__"}
# 构建/暂存目录不是源码：build-x86、build-pi653、pi-stage653 里的 .cmake/.qml
# 是生成物，列进清单只会淹没真正的源码（旧版本曾因此多出 1500 行）。
SKIP_DIR_EXACT = {"build", "dist"}
SKIP_DIR_PREFIXES = ("build-", "pi-stage", ".qt")
# Vendored trees are cited by subtree instead of file by file: a 1000-line dump
# is not navigation. Everything else is listed in full.
# 上游 #73 把固件提升为根 esp/ 之后，ESP-IDF 的 managed_components 与 LVGL 运行时
# 也在仓库里；它们和 third_party/ 一样属于 vendored，逐文件列出只会淹没导航。
VENDORED_MARKERS = ("/managed_components/", "/lvgl/")


def vendored_key(path: str) -> str | None:
    """返回该文件所属的 vendored 子树前缀；不属于则返回 None。"""
    if path.startswith("third_party/"):
        return "third_party/" + path.split("/")[1] + "/"
    if path.startswith("archive/"):
        return "archive/" + path.split("/")[1] + "/"
    for marker in VENDORED_MARKERS:
        index = path.find(marker)
        if index >= 0:
            return path[: index + len(marker)]
    return None


def source_files() -> list[str]:
    files = []
    for path in ROOT.rglob("*"):
        if not path.is_file() or any(part in SKIP_PARTS for part in path.parts):
            continue
        dirs = path.relative_to(ROOT).parts[:-1]
        if any(part in SKIP_DIR_EXACT or part.startswith(SKIP_DIR_PREFIXES) for part in dirs):
            continue
        if path.name == "CMakeLists.txt" or path.suffix.lower() in CODE_SUFFIXES:
            files.append(path.relative_to(ROOT).as_posix())
    return sorted(files)


def main() -> None:
    files = source_files()
    grouped = {name: [p for p in files if p.startswith(name + "/")] for name in ROOTS}
    lines = [
        "# 项目代码结构图（QML / 源码总览）",
        "",
        "> 自动生成。重新盘点并更新本文：`python3 tools/generate_project_code_map.py`。",
        f"> 生成时间：{datetime.now().strftime('%Y-%m-%d %H:%M')}（本地时区）。",
        "> 文件清单包含仓库内维护的代码/构建脚本，排除 `.git`、`node_modules`、`__pycache__`、构建输出及非代码素材/配置。",
        "> `third_party/`、`archive/`、ESP-IDF `managed_components/` 与 LVGL 运行时按子目录汇总；其余目录逐文件列出。",
        "> ESP32 固件就在本仓库的根目录 `esp/`（上游 `#73` 起不再有 `sdk/` 快照目录），下一节按固件工程列出。",
        "",
        "## 架构简图",
        "",
        "```mermaid",
        "flowchart TB",
        "    User[用户 / 触控] --> QML[Qt Quick / QML 界面]",
        "    QML --> App[Qt 应用生命周期与路由]",
        "    App --> Core[连接、会话、模块与页面模型]",
        "    Core --> Protocol[PiBridge 协议 / BLE / LAN / Pogo 控制]",
        "    Core --> Plugin[外部 ESP 模块 C ABI]",
        "    QML --> UI[terminal_ui 原生 UI 库]",
        "    UI --> Music[terminal_music：MusicService / Qt Multimedia]",
        "    Music --> API[按需启动的 Node 音乐 API]",
        "    Music --> Cache[整曲磁盘缓存 → 本地定位播放]",
        "    QML --> System[terminal_system：系统工具 / 模糊 / 文件 / 音量]",
        "    System --> Linux[Linux：音频、USB、输入与设备]",
        "    Firmware[ESP32-S3 固件：桥接器 / Pi 模块] --> Shared[共享 LinkIt / 业务数据 / 传感器组件]",
        "    Protocol <--> Firmware",
        "    Tests[Qt / Python / Node 回归测试] -.验证.-> App",
        "    Tests -.验证.-> Firmware",
        "    Reference[third_party/YesPlayMusic 算法参考] -.仅参考，不构建部署.-> Music",
        "```",
        "",
        "## QML 界面与原生代码关系",
        "",
        "```mermaid",
        "flowchart LR",
        "    Main[qml/Main.qml] --> Pages[播放器 / 文件 / 编辑器 / 启动遮罩]",
        "    Main --> SharedQml[Theme / I18n / MaterialIcon / 通用控件]",
        "    Main --> Blur[BlurCache → CachedBlur → BlurItem]",
        "    Pages --> AppCpp[src/app：Application / Runtime / Options / Diagnostics]",
        "    Pages --> UiCpp[src/ui：TerminalUi / SystemTools / Storage / Volume]",
        "    Pages --> MusicCpp[MusicPlayer → MusicService → Qt Network / MediaPlayer]",
        "    Pages --> Settings[SettingsPage：13 分类 / SettingsSection / SettingsRow / SettingsPopupSelect]",
        "    AppCpp --> CoreCpp[src/core：连接 / 状态机 / 模块 / 包接收 / EdgePairing]",
        "    CoreCpp --> HvClient[HypervisorClient → UNIX socket]",
        "    HvClient --> Hv[src/hypervisor：mt-hypervisor daemon / 规则 / 聚合 / outbox]",
        "    Hv --> L1Out[L1OutClient → 本机 34007 advice 通道]",
        "    Pages --> Perf[PerformanceMonitor → PerformanceOverlay HUD]",
        "    CoreCpp --> Wire[src/transport + src/protocol]",
        "    Wire --> Esp[esp：桥接器 / Pi 模块 / 共享组件]",
        "    MusicCpp --> Node[music_api：第三方 API adapter]",
        "```",
        "",
        "## 所有代码文件",
        "",
        f"共 **{len(files)} 个**代码/构建脚本文件（不含依赖目录 `node_modules`）。下列清单按仓库目录列出，vendored 子树按目录汇总：",
        "",
    ]
    for root, paths in grouped.items():
        if not paths:
            continue
        normal: list[str] = []
        vendored: dict[str, int] = {}
        for path in paths:
            key = vendored_key(path)
            if key is None:
                normal.append(path)
            else:
                vendored[key] = vendored.get(key, 0) + 1
        if normal:
            lines.extend((f"### `{root}/`（{len(normal)} 个）", "", "```text", *normal, "```", ""))
        if vendored:
            lines.extend(vendored_section(root, vendored))
    OUTPUT.write_text("\n".join(lines), encoding="utf-8")
    print(f"Wrote {OUTPUT.relative_to(ROOT)}: {len(files)} source/code files")


def vendored_section(root: str, counts: dict[str, int]) -> list[str]:
    """把一个目录下的 vendored 子树汇总成“每棵子树一行”。"""
    total = sum(counts.values())
    width = max(len(name) for name in counts)
    body = [f"{name.ljust(width)}  {count:>5} 个" for name, count in sorted(counts.items())]
    return [
        f"### `{root}/` 中的 vendored 子树（{total} 个，按子树汇总）",
        "",
        "```text",
        *body,
        "```",
        "",
    ]


if __name__ == "__main__":
    main()
