#!/usr/bin/env bash
# 安装仓库 skills/ 目录下的一个 Agent Skill。
set -euo pipefail

usage() {
  cat <<'EOF'
用法：./skills/install-skill.sh <skill> [--target DIR] [--force]

  <skill>         skills/ 下的技能目录名（小写字母、数字、连字符）
  --target DIR    技能根目录；也可用环境变量 AGENT_SKILLS_DIR
  --force         替换已存在的同名技能（先校验目标像一个技能目录）

说明：
  - 必须通过 --target 或 AGENT_SKILLS_DIR 指定技能根目录；未指定时报错并提示用法。
  - --target 优先于 AGENT_SKILLS_DIR。
  - 校验 SKILL.md 存在且 frontmatter 的 name 与目录名一致。
  - 整个技能目录原样复制（保留可执行位），并清理 __pycache__ 与 *.pyc。
  - 不得用本脚本覆盖源仓库目录或真实已有技能的未知内容。
EOF
}

die() {
  echo "错误：$*" >&2
  exit 64
}

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
skill=""
target_root=""
force=0

while [ "$#" -gt 0 ]; do
  case "$1" in
    -h|--help)
      usage
      exit 0
      ;;
    --force)
      force=1
      shift
      ;;
    --target)
      if [ "$#" -lt 2 ] || [ -z "${2:-}" ]; then
        die "--target 需要一个目录参数"
      fi
      target_root="$2"
      shift 2
      ;;
    --target=*)
      target_root="${1#--target=}"
      if [ -z "$target_root" ]; then
        die "--target 需要一个目录参数"
      fi
      shift
      ;;
    --)
      shift
      if [ "$#" -ne 1 ] || [ -n "$skill" ]; then
        die "只能指定一个技能名"
      fi
      skill="$1"
      shift
      ;;
    -*)
      die "未知选项：$1"
      ;;
    *)
      if [ -n "$skill" ]; then
        die "只能指定一个技能名"
      fi
      skill="$1"
      shift
      ;;
  esac
done

if [ -z "$skill" ]; then
  usage >&2
  exit 64
fi
if ! [[ "$skill" =~ ^[a-z0-9]+(-[a-z0-9]+)*$ ]]; then
  die "技能名无效：$skill（只允许小写字母、数字和连字符）"
fi

source_dir="$script_dir/$skill"
if [ -L "$source_dir" ]; then
  die "技能目录不能是符号链接：$source_dir"
fi
if [ ! -d "$source_dir" ]; then
  die "技能不存在：$source_dir"
fi
if [ ! -f "$source_dir/SKILL.md" ]; then
  die "技能缺少 SKILL.md：$source_dir/SKILL.md"
fi
if [ "$(sed -n '1p' "$source_dir/SKILL.md")" != "---" ]; then
  die "SKILL.md 缺少 frontmatter：$source_dir/SKILL.md"
fi

frontmatter_name="$(
  awk 'NR == 1 { next } $0 == "---" { exit } /^name:[[:space:]]*/ {
    sub(/^name:[[:space:]]*/, "")
    print
    exit
  }' "$source_dir/SKILL.md"
)"
frontmatter_name="${frontmatter_name%$'\r'}"
frontmatter_name="${frontmatter_name#\"}"
frontmatter_name="${frontmatter_name%\"}"
frontmatter_name="${frontmatter_name#'}"
frontmatter_name="${frontmatter_name%'}"
if [ -z "$frontmatter_name" ]; then
  die "SKILL.md 的 frontmatter 缺少 name：$source_dir/SKILL.md"
fi
if ! [[ "$frontmatter_name" =~ ^[a-z0-9]+(-[a-z0-9]+)*$ ]]; then
  die "frontmatter name 无效：$frontmatter_name（只允许小写字母、数字和连字符）"
fi
if [ "$frontmatter_name" != "$skill" ]; then
  die "frontmatter name（$frontmatter_name）与技能目录（$skill）不一致"
fi

if [ -z "$target_root" ]; then
  if [ -n "${AGENT_SKILLS_DIR:-}" ]; then
    target_root="$AGENT_SKILLS_DIR"
  else
    echo "错误：未指定技能安装目录。请使用 --target DIR 或设置 AGENT_SKILLS_DIR。" >&2
    usage >&2
    exit 64
  fi
fi

target_root="${target_root%/}"
if [ -z "$target_root" ] || [ "$target_root" = "/" ]; then
  die "拒绝安装到根目录或无名称的目标"
fi
mkdir -p -- "$target_root"
if [ ! -d "$target_root" ]; then
  die "目标不是目录：$target_root"
fi

target_root_abs="$(cd -- "$target_root" && pwd -P)"
if [ "$target_root_abs" = "/" ]; then
  die "拒绝安装到根目录"
fi
source_real="$(cd -- "$source_dir" && pwd -P)"
dest="$target_root_abs/$skill"
case "$dest" in
  "$source_real"|"$source_real"/*)
    die "安装目标位于源技能目录内或与其相同，拒绝覆盖：$dest"
    ;;
esac

if [ -e "$dest" ] || [ -L "$dest" ]; then
  if [ -L "$dest" ]; then
    die "目标技能是符号链接，拒绝覆盖：$dest"
  fi
  if [ ! -d "$dest" ]; then
    die "目标已存在且不是目录：$dest"
  fi
  if [ "$force" -ne 1 ]; then
    echo "技能已存在：$dest" >&2
    echo "如需替换，请显式加 --force" >&2
    exit 1
  fi
  if [ ! -f "$dest/SKILL.md" ]; then
    die "目标目录不像已安装技能（缺少 SKILL.md），拒绝强制覆盖：$dest"
  fi
  rm -rf -- "$dest"
fi

mkdir -p -- "$dest"
cp -a -- "$source_dir/." "$dest/"
find "$dest" -type d -name '__pycache__' -prune -exec rm -rf -- {} +
find "$dest" -type f -name '*.pyc' -delete

echo "已安装技能：$dest"
echo "技能名：$frontmatter_name"
echo "提示：新会话或重新加载技能后即可发现；更新时使用 --force。"
