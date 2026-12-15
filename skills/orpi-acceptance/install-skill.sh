#!/usr/bin/env bash
# Install the orpi-acceptance DSH skill into ~/.dsh/skills/orpi-acceptance.
set -euo pipefail

SOURCE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TARGET="${HOME}/.dsh/skills/orpi-acceptance"
FORCE=0
if [ "${1:-}" = "--force" ]; then
  FORCE=1
elif [ -n "${1:-}" ]; then
  echo "用法：$0 [--force]" >&2
  exit 64
fi

case "$TARGET" in
  "${HOME}/.dsh/skills/orpi-acceptance") ;;
  *) echo "拒绝操作异常目标：$TARGET" >&2; exit 64 ;;
esac

if [ ! -f "$SOURCE_DIR/SKILL.md" ] || [ ! -f "$SOURCE_DIR/scripts/toolchain/acceptance.py" ]; then
  echo "源目录不是完整的 orpi-acceptance 技能：$SOURCE_DIR" >&2
  exit 64
fi

if [ -e "$TARGET" ]; then
  if [ "$FORCE" -ne 1 ]; then
    echo "技能已存在：$TARGET" >&2
    echo "如要替换，请显式执行：$0 --force" >&2
    exit 1
  fi
  rm -rf -- "$TARGET"
fi

mkdir -p "$TARGET/references" "$TARGET/scripts"
cp "$SOURCE_DIR/SKILL.md" "$TARGET/SKILL.md"
cp -R "$SOURCE_DIR/references/." "$TARGET/references/"
cp "$SOURCE_DIR/scripts/acceptance.toml" "$TARGET/scripts/acceptance.toml"
cp "$SOURCE_DIR/scripts/acceptance.env.example" "$TARGET/scripts/acceptance.env.example"
cp -R "$SOURCE_DIR/scripts/toolchain" "$TARGET/scripts/toolchain"
find "$TARGET" -type d -name __pycache__ -prune -exec rm -rf {} +
find "$TARGET" -type f -name '*.pyc' -delete
chmod +x "$TARGET/scripts/toolchain/acceptance.py"

echo "已安装技能：$TARGET"
echo "工具链入口：$TARGET/scripts/toolchain/acceptance.py"
echo "技能配置副本：$TARGET/scripts/acceptance.toml"
echo "提示：新会话或重新加载技能后才能发现该技能；证据默认写到配置目录的 scripts/runs/，不要提交回仓库。"
