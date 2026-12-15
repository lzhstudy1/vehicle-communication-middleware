# 🚗 车载通信中间件 VCM (Vehicle Communication Middleware)

本项目是一个基于 Linux SocketCAN 实现的**轻量级车载通信中间件**，模拟真实车载 ECU 的底层通信与诊断协议栈：覆盖原始 CAN 帧收发、DBC 信号解析、ISO-TP 多帧传输，以及基于 ISO 14229 的 UDS 诊断服务。

## ✨ 核心特性

- 📡 **SocketCAN 封装**：`CanSocket` 封装 CAN raw socket 的打开/收发/超时；支持单条或批量硬件过滤掩码，并可从 `config/filters.txt` 加载过滤规则。
- 🔌 **驱动抽象（ICanDriver）**：协议层只依赖纯虚接口 `ICanDriver`；`SocketCANDriver` 是真实适配器，`tests/mock_Can_Driver.hpp` 提供无硬件 Mock，ISO-TP / UDS 测试无需真实 CAN 设备即可运行。
- 📦 **传输层协议（ISO-TP）**：完整实现 ISO 15765-2 单帧/多帧收发，支持流控帧（FC）、块大小（BS）、最小间隔（STmin）、SN 序号校验；接收缓冲区上限 512 字节，超限回复 `FS=2`（Overflow），N_Cr 超时 1000ms。
- 🛠 **诊断服务（UDS / ISO 14229）**：`UdsServer` 实现 `0x10` 会话控制、`0x3E` TesterPresent、`0x22` 读 DID、`0x27` 安全访问、`0x2E` 写 DID、`0x31` 例程控制、`0x14` 清除 DTC、`0x19` 读取 DTC；带 NRC 响应、S3 超时会话回退、`0x27` 失败 3 次锁定 10 秒、长任务 `0x78`（P2* 2s 周期重发）。
- 📊 **信号解析（DBC）**：支持 Intel（小端）/ Motorola（大端）字节序、跨字节提取、补码符号扩展、factor/offset 换算与范围检查；`scripts/dbc_generator.py` 从 `.dbc` 生成类型化 C++ 信号常量/编解码头。
- 🧵 **并发与调度**：`CanDispatcher` 作为全车唯一收帧点按 ID 分发；`SignalMonitor` 缓存信号指针解码到线程安全的 `VehicleState` 黑板；`TaskScheduler` 提供单 worker 线程的定时/事件任务调度（优先级、取消、异常隔离）。
- 🧰 **工程化支持**：CMake 多目标构建，Google Test 单元测试（82 tests / 14 suites），支持 clang ThreadSanitizer 数据竞争检测与 lcov 覆盖率采集（当前生产代码行覆盖率约 83%）。

## 🏗️ 系统架构

```text
+---------------------------------------------------------------+
|                   Application (app/main.cpp)                  |
|    vcm_app（ECU 端）               vcm_client（诊断仪端）      |
+---------------------------------------------------------------+
|   UdsServer (0x10/0x3E/0x22/0x27/0x2E/0x31/0x14/0x19)         |
|   ISO-TP (IsoTpSender / IsoTpReceiver)                        |
+---------------------------------------------------------------+
|   CanDispatcher  |  SignalMonitor  |  VehicleState  |  DTC    |
|   TaskScheduler  |  ThreadSafeQueue                              |
+---------------------------------------------------------------+
|   SignalDatabase (DBC -> JSON / 生成头)                       |
+---------------------------------------------------------------+
|   ICanDriver  <---  SocketCANDriver  --->  CanSocket / CanFrame|
+---------------------------------------------------------------+
|   Foundation: Logger / CMake / 测试与脚本                      |
+---------------------------------------------------------------+
```

## 📂 目录结构

```text
vcm/
├── app/                  # 主程序：ECU 端 vcm_app 与诊断仪端 vcm_client
├── config/
│   ├── vehicle.dbc       # DBC 数据库
│   ├── vehicle.json      # 由 DBC 导出的信号配置（dbc_to_json.py）
│   └── filters.txt       # CAN 接收过滤器配置
├── include/vcm/          # 核心头文件（ICanDriver / SocketCAN / ISO-TP / UDS / 信号 / 调度器等）
├── src/                  # 核心实现（vcm_core 静态库）
├── tests/                # Google Test 单元测试 + Mock 驱动
├── scripts/
│   ├── fetch_deps.sh     # 一次性缓存第三方依赖到 .deps/
│   ├── setup_vcan0.sh    # 创建并启用 vcan0
│   ├── run_tsan.sh       # TSAN 构建测试入口（自动 setarch -R）
│   ├── run_coverage.sh   # 覆盖率采集与 HTML 报告
│   ├── dbc_to_json.py    # DBC -> JSON
│   └── dbc_generator.py  # DBC -> build/generated/can_signals.hpp
└── CMakeLists.txt
```

## 🛠️ 快速开始

### 1. 环境依赖
- Ubuntu 22.04（或更高版本）
- CMake >= 3.16、GCC >= 11 或 clang（C++17）
- Python 3（构建时生成 `can_signals.hpp`，默认开启）
- `can-utils`（调试用）与 `vcan` 内核模块

```bash
sudo apt update
sudo apt install build-essential cmake python3 can-utils
```

第三方依赖（nlohmann_json v3.11.3、googletest v1.14.0）固定缓存到源码树 `.deps/`：
```bash
./scripts/fetch_deps.sh      # 首次运行，之后所有 build* 目录离线复用
```

### 2. 启用虚拟 CAN 总线 (vcan0)
```bash
./scripts/setup_vcan0.sh     # 等价于 modprobe vcan + ip link add/up vcan0
```
> 若宿主机没有创建 vcan 的权限/模块，可在独立网络命名空间里临时创建：
> `unshare -Urn bash -c 'ip link add dev vcan0 type vcan && ip link set up vcan0 && ./build/tests/vcm_tests'`

### 3. 编译与测试
```bash
cmake -S . -B build
cmake --build build -j$(nproc)

# 运行全部单元测试（82 tests / 14 suites）
ctest --test-dir build --output-on-failure
# 或直接运行：./build/tests/vcm_tests
```
> ⚠️ 部分用例（CanSocket / ISO-TP / UDS 等）依赖 `vcan0` 存在且 UP，否则会报
> `ioctl SIOCGIFINDEX: No such device`。另有两个性能集成测试（延迟/抖动断言）在 TSAN 下自动 `GTEST_SKIP`。

### 4. 运行端到端联调
```bash
# 终端 1：ECU 端（需在项目根目录运行，以便找到 config/vehicle.json）
./build/app/vcm_app            # 可选参数：vcm_app [接口] [json路径]

# 终端 2：诊断仪端（交互式发送 UDS 请求）
./build/app/vcm_client
```

## 🧪 进阶测试与质量保证

**开启 ThreadSanitizer (TSan) 验证多线程安全**：

> ⚠️ TSan 请用 **clang** 跑，不要用 GCC。GCC 11/12 的 libtsan 没有拦截 `pthread_cond_clockwait`，
> 而 libstdc++11 的 `cv_.wait_until(steady_clock)` 正好走它 —— 超时等待期间的 mutex 释放/重获对
> TSan 不可见，会在 `TaskScheduler` 上产出 1 条伪 double lock + 16 条伪 data race。
> clang 的 compiler-rt 已覆盖该拦截器，同一份代码零告警。（GCC 的 `build-tsan` 保留，仅做交叉验证：
> 两边同位置都报 = 真竞争；只有 GCC 报 = 工具盲区。）

```bash
sudo apt install -y clang

# 独立构建目录（CMake 会缓存编译器，不能复用 build/）；依赖自动从 .deps/ 复用
cmake -S . -B build-tsan-clang \
      -DCMAKE_CXX_COMPILER=$(command -v clang++) \
      -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DENABLE_TSAN=ON
cmake --build build-tsan-clang -j$(nproc)

# 跑测试：必须关 ASLR，否则 libtsan 在 main() 前就 FATAL 并 exit=66
./scripts/run_tsan.sh                                          # 全量
./scripts/run_tsan.sh build-tsan-clang --gtest_filter='*TaskScheduler*'
```

`ctest` 也可以直接用，`tests/CMakeLists.txt` 已把 `setarch -R` 固化进 `add_test`：
```bash
ctest --test-dir build-tsan-clang --output-on-failure
```

**覆盖率**：
```bash
./scripts/run_coverage.sh
# 生成 coverage.info 与 coverage_html/index.html
# 最近一次：整体行 91.2%（含测试），src+include 生产代码行 83.0%（1063/1281），函数 91.9%
```

## 📝 协议实现说明
- **CAN 过滤**：支持按 ID 或掩码过滤（如 `0x100 / 0x700` 匹配 `0x100~0x1FF`）；配置文件每行 `<can_id> <can_mask>`，支持 `#` 注释。
- **ISO-TP 流控**：接收端缓冲区上限 512 字节，超出时回复 `FS=2`（Overflow）终止传输；多帧遵循对端 FC 的 BS 与 STmin，校验 SN 连续性，N_Cr 超时 1000ms。
- **字节序处理**：`SignalDatabase` 针对 Motorola 跨字节信号使用按位游标算法提取；`dbc_generator.py` 生成的头文件与数据库实现经过 `tests/test_generated_header.cpp` 的漂移/对拍测试（pack/unpack 结果一致）。
- **UDS 定时器**：S3_server 默认 5000ms、P2* 默认 2000ms，可通过 `UdsTiming` 注入缩短值用于测试；`0x27` 的 3 次/10s 为 OEM 标定量。
