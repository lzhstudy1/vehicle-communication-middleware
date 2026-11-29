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

# 复用已下载的依赖路径（请确保这些路径真实存在）
GTEST_SRC_DIR="$PROJECT_DIR/build/_deps/googletest-src"
JSON_SRC_DIR="$PROJECT_DIR/build/_deps/nlohmann_json-src"

# 切换到项目根目录
cd "$PROJECT_DIR"
echo "📂 当前目录: $PWD"

# ==========================================
# 1) 清理旧数据 (可选，但强烈建议)
# ==========================================
echo "🧹 清理旧的覆盖率数据..."
rm -f "$COVERAGE_FILE"
rm -rf "$HTML_DIR"
# 如果 build-cov 存在，清理 .gcda 文件
if [ -d "$BUILD_DIR" ]; then
    lcov --zerocounters --directory "$BUILD_DIR" > /dev/null 2>&1 || true
fi

# ==========================================
# 2) CMake 配置
# ==========================================
echo "⚙️ 正在配置 CMake..."
cmake -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Debug -DENABLE_COVERAGE=ON \
      -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$GTEST_SRC_DIR" \
      -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON="$JSON_SRC_DIR"

# ==========================================
# 3) 编译项目
# ==========================================
echo "🔨 正在编译..."
cmake --build "$BUILD_DIR" -j$(nproc)

# ==========================================
# 4) 运行测试 (必须在虚拟网络环境中)
# ==========================================
echo "🚀 正在虚拟网络环境中运行测试..."
# 注意：确保 TEST_DATA_DIR 的配置目录路径正确
unshare -Urn bash -c "ip link add dev vcan0 type vcan && ip link set up vcan0 && \
  TEST_DATA_DIR='$PROJECT_DIR/config' ./$BUILD_DIR/tests/vcm_tests"

# ==========================================
# 5) 采集覆盖率数据
# ==========================================
echo "📊 正在采集覆盖率数据 (过滤中文警告)..."
lcov --capture --directory "$BUILD_DIR" --rc lcov_branch_coverage=1 \
     --output-file "$COVERAGE_FILE" 2>/dev/null

# ==========================================
# 6) 过滤无关代码 (只留自己的业务代码)
# ==========================================
echo "✂️ 正在过滤系统库和第三方依赖..."
lcov --remove "$COVERAGE_FILE" \
     '/usr/*' '*/_deps/*' '/opt/*' \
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