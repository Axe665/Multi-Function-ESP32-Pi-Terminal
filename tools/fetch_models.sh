#!/usr/bin/env bash
# 下载不入 git 的模型权重与训练数据集（GitHub Release，tag 见 models/manifest.json）。
# 只下载缺失或校验不符的文件；先写 .partdl 再改名，中断不会留下半截文件。
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MANIFEST="$ROOT/models/manifest.json"
[ -f "$MANIFEST" ] || { echo "缺少 $MANIFEST" >&2; exit 2; }

command -v python3 >/dev/null || { echo "需要 python3 解析 manifest" >&2; exit 2; }
command -v curl >/dev/null || { echo "需要 curl" >&2; exit 2; }

TAG="${ORPI_MODELS_TAG:-$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["release_tag"])' "$MANIFEST")}"
SLUG="${ORPI_MODELS_REPO:-$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["repo"])' "$MANIFEST")}"
BASE="https://github.com/$SLUG/releases/download/$TAG"

status=0
while IFS=$'\t' read -r path asset sha size required; do
    [ -n "$path" ] || continue
    dest="$ROOT/$path"
    if [ -f "$dest" ]; then
        got="$(sha256sum "$dest" | cut -d' ' -f1)"
        if [ "$got" = "$sha" ]; then
            echo "OK   $path（已存在）"
            continue
        fi
        echo "校验不符，重新下载 $path" >&2
    fi
    mkdir -p "$(dirname "$dest")"
    echo "下载 $asset → $path"
    if ! curl -fSL --retry 3 -o "$dest.partdl" "$BASE/$asset"; then
        rm -f "$dest.partdl"
        if [ "$required" = "false" ]; then
            echo "跳过可选文件 $asset（下载失败）" >&2
            continue
        fi
        echo "下载失败 $asset" >&2
        status=1
        continue
    fi
    got="$(sha256sum "$dest.partdl" | cut -d' ' -f1)"
    if [ "$got" != "$sha" ]; then
        echo "FAIL $path（期望 $sha，实得 $got）" >&2
        rm -f "$dest.partdl"
        status=1
        continue
    fi
    actual_size="$(stat -c '%s' "$dest.partdl")"
    if [ "$actual_size" != "$size" ]; then
        echo "FAIL $path（期望 $size 字节，实得 $actual_size）" >&2
        rm -f "$dest.partdl"
        status=1
        continue
    fi
    mv "$dest.partdl" "$dest"
    echo "OK   $path"
done < <(python3 - "$MANIFEST" <<'PY'
import json, sys
data = json.load(open(sys.argv[1]))
for item in data.get("files", []):
    print("\t".join([
        item["path"], item["release_asset"], item["sha256"],
        str(item["size"]), "true" if item.get("required") else "false",
    ]))
PY
)

# 端内随包模型（pi_terminal/models/advice/manifest.json，distribution.mode=bundle-only）：
# 附录 G 规定「随整包发布；不热更、不从网络下载」，所以这里**只校验、不下载**。
# 文件缺失不算失败——它由整包/交付包提供；校验不符才算失败（说明随包内容被改坏）。
BUNDLE_MANIFEST="$ROOT/pi_terminal/models/advice/manifest.json"
if [ -f "$BUNDLE_MANIFEST" ]; then
    BUNDLE_DIR="$(dirname "$BUNDLE_MANIFEST")"
    while IFS=$'\t' read -r path sha size; do
        [ -n "$path" ] || continue
        dest="$BUNDLE_DIR/$path"
        label="pi_terminal/models/advice/$path"
        if [ ! -f "$dest" ]; then
            echo "SKIP $label（bundle-only：随整包发布，不从网络下载）" >&2
            continue
        fi
        got="$(sha256sum "$dest" | cut -d' ' -f1)"
        if [ "$got" != "$sha" ]; then
            echo "FAIL $label（期望 $sha，实得 $got）" >&2
            status=1
            continue
        fi
        actual_size="$(stat -c '%s' "$dest")"
        if [ "$actual_size" != "$size" ]; then
            echo "FAIL $label（期望 $size 字节，实得 $actual_size）" >&2
            status=1
            continue
        fi
        echo "OK   $label（已存在）"
    done < <(python3 - "$BUNDLE_MANIFEST" <<'PY'
import json, sys
data = json.load(open(sys.argv[1]))
if data.get("distribution", {}).get("mode") != "bundle-only":
    sys.exit(0)   # 非随包清单不归本段处理
for item in data.get("files", []):
    print("\t".join([item["path"], item["sha256"], str(item["size"])]))
PY
)
fi

exit "$status"
