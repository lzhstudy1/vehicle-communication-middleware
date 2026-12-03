#!/bin/bash

# 遇到错误立即退出
set -e

# ==========================================
# 配置变量区
# ==========================================
PROJECT_DIR="/home/lzh/桌面/plan/vcm"
BUILD_DIR="build-cov"
COVERAGE_FILE="coverage.info"
HTML_DIR="coverage_html"

# 依赖源码缓存（fetch_deps.sh 下载到 .deps/，不是 build/_deps/）
DEPS_DIR="$PROJECT_DIR/.deps"

# 切换到项目根目录
cd "$PROJECT_DIR"
echo "📂 当前目录: $PWD"

# ==========================================
# 1) 清理旧数据
# ==========================================
echo "🧹 清理旧的覆盖率数据..."
rm -f "$COVERAGE_FILE"
rm -rf "$HTML_DIR"
if [ -d "$BUILD_DIR" ]; then
    lcov --zerocounters --directory "$BUILD_DIR" > /dev/null 2>&1 || true
fi

# ==========================================
# 2) CMake 配置
#    依赖目录存在就显式指过去（避免联网 clone）；不存在也由顶层
#    CMakeLists 的 .deps 自动探测兜底。
# ==========================================
echo "⚙️ 正在配置 CMake..."
CMAKE_ARGS=(-S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Debug -DENABLE_COVERAGE=ON -DGENERATE_SIGNALS=ON)
if [ -d "$DEPS_DIR/googletest-src" ]; then
    CMAKE_ARGS+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$DEPS_DIR/googletest-src")
fi
if [ -d "$DEPS_DIR/nlohmann_json-src" ]; then
    CMAKE_ARGS+=(-DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON="$DEPS_DIR/nlohmann_json-src")
fi
cmake "${CMAKE_ARGS[@]}"

# ==========================================
# 3) 编译项目
# ==========================================
echo "🔨 正在编译..."
cmake --build "$BUILD_DIR" -j"$(nproc)"

# ==========================================
# 4) 运行测试
#    CAN 用例需要 vcan0。优先在独立网络命名空间里造一个；造不出来
#    （比如内核没开 CAN 或没有 unshare 权限）就退回宿主上已有的 vcan0。
# ==========================================
echo "🚀 正在运行测试..."
if unshare -Urn true >/dev/null 2>&1; then
    unshare -Urn bash -c "ip link add dev vcan0 type vcan 2>/dev/null || true; \
      ip link set up vcan0 && \
      TEST_DATA_DIR='$PROJECT_DIR/config' ./$BUILD_DIR/tests/vcm_tests"
else
    echo "⚠️  unshare 不可用，直接使用宿主 vcan0"
    TEST_DATA_DIR="$PROJECT_DIR/config" "./$BUILD_DIR/tests/vcm_tests"
fi

# ==========================================
# 5) 采集覆盖率数据
# ==========================================
echo "📊 正在采集覆盖率数据..."
lcov --capture --directory "$BUILD_DIR" --rc lcov_branch_coverage=1 \
     --output-file "$COVERAGE_FILE" 2>/dev/null

# ==========================================
# 6) 过滤无关代码（只留自己的业务代码）
# ==========================================
echo "✂️  正在过滤系统库和第三方依赖..."
lcov --remove "$COVERAGE_FILE" \
     '/usr/*' '*/.deps/*' '*/_deps/*' \
     --rc lcov_branch_coverage=1 --output-file "$COVERAGE_FILE" 2>/dev/null

# ==========================================
# 7) 打印覆盖率摘要
# ==========================================
echo "📈 覆盖率摘要:"
lcov --summary "$COVERAGE_FILE" --rc lcov_branch_coverage=1

# ==========================================
# 8) 生成 HTML 报告
# ==========================================
echo "🌐 正在生成 HTML 报告..."
genhtml "$COVERAGE_FILE" --rc lcov_branch_coverage=1 -o "$HTML_DIR"

echo "✅ 全部完成！报告已生成： file://$PROJECT_DIR/$HTML_DIR/index.html"
