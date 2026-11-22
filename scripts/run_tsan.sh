#!/usr/bin/env bash
# 统一入口：在 TSAN 构建目录里跑单测，自动带上 setarch -R。
#
# 为什么要 setarch -R：Ubuntu 默认 PIE + vm.mmap_rnd_bits=32 时，libtsan 会在
# main() 之前就 FATAL "unexpected memory mapping" 并 exit=66，看起来像用例失败，
# 其实一行代码都没跑。-no-pie 和改 sysctl 都不需要。
#
# 为什么用 clang 的 TSAN：GCC 11/12 的 libtsan 不拦截 pthread_cond_clockwait，
# 而 libstdc++11 的 cv_.wait_until(steady_clock) 走的就是它 -> 超时等待期间的
# mutex 释放/重获对 TSAN 不可见，会产出伪 double lock / 伪 data race。
# clang(compiler-rt) 已覆盖该拦截器。GCC 的 build-tsan 仅保留做交叉验证。
#
# 用法：
#   ./scripts/run_tsan.sh                                    # 跑 build-tsan-clang 全量
#   ./scripts/run_tsan.sh build-tsan-clang --gtest_filter='*TaskScheduler*'
#   ./scripts/run_tsan.sh build-tsan                         # gcc 版（会有已知假阳性）
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${1:-$ROOT/build-tsan-clang}"
shift || true

if [[ ! -x "$BUILD/tests/vcm_tests" ]]; then
    echo "找不到 $BUILD/tests/vcm_tests，请先配置并构建：" >&2
    echo "  cmake -S \"$ROOT\" -B \"$BUILD\" -DCMAKE_CXX_COMPILER=\$(command -v clang++) \\" >&2
    echo "        -DCMAKE_BUILD_TYPE=RelWithDebInfo -DENABLE_TSAN=ON \\" >&2
    echo "        -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=\"$ROOT/build/_deps/googletest-src\" \\" >&2
    echo "        -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=\"$ROOT/build/_deps/nlohmann_json-src\"" >&2
    echo "  cmake --build \"$BUILD\" -j\$(nproc)" >&2
    exit 1
fi

exec setarch "$(uname -m)" -R "$BUILD/tests/vcm_tests" "$@"
