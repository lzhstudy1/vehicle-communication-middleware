#!/usr/bin/env bash
# 一次性拉取第三方依赖源码到 <源码树>/.deps/，之后任何 build-xxx 目录
# configure 都直接复用，不再联网（CMakeLists.txt 里的 VCM_DEPS_CACHE 逻辑）。
#
# 用法：
#   ./scripts/fetch_deps.sh                 # 已存在则跳过
#   ./scripts/fetch_deps.sh --force         # 删掉重拉
#   VCM_DEPS_CACHE=/path/to/cache ./scripts/fetch_deps.sh
#
# 本机访问 GitHub 的 TLS 校验时好时坏，所以默认禁用 git 的证书校验（仅限
# 本命令的 clone 过程，不改全局配置）。想严格校验就 GIT_SSL_NO_VERIFY=0。
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CACHE="${VCM_DEPS_CACHE:-$ROOT/.deps}"
FORCE=0
[[ "${1:-}" == "--force" ]] && FORCE=1

mkdir -p "$CACHE"

fetch() {
    local name="$1" url="$2" tag="$3"
    local dir="$CACHE/$name-src"
    if [[ -f "$dir/CMakeLists.txt" && $FORCE -eq 0 ]]; then
        echo "[skip ] $name ($tag) 已在 $dir"
        return 0
    fi
    [[ $FORCE -eq 1 ]] && rm -rf "$dir"
    echo "[fetch] $name $tag -> $dir"
    local ssl_args=()
    [[ "${GIT_SSL_NO_VERIFY:-0}" != "0" ]] || ssl_args=(-c http.sslVerify=false)
    git "${ssl_args[@]}" clone --depth 1 --branch "$tag" "$url" "$dir" \
        || { echo "[失败] $name：可手动把源码放到 $dir 后重试"; return 1; }
}

fetch nlohmann_json https://github.com/nlohmann/json.git       v3.11.3
fetch googletest     https://github.com/google/googletest.git  v1.14.0

echo "依赖就绪：$CACHE"
