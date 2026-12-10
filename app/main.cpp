// ============================================================
//  app/main.cpp —— ECU 侧主程序（第 21 周实现）
//
//  线程模型（这是本周最重要的一张图）：
//
//    [dispatcher 线程]  唯一 read() 真实 socket
//         │  收到一帧
//         ├─(id==0x7E0)──> CanChannel 队列 ──> UdsReceiver/UdsSender（main 线程里 poll）
//         └─(id==0x100/0x101)─> SignalMonitor ──> VehicleState（黑板）
//
//    [main 线程]        server.poll() 处理 UDS 请求 + 每秒打印一次状态
//
//  为什么必须这样：IsoTpReceiver::receive() 内部会把 ID 不匹配的帧直接丢弃，
//  若让它和别的组件各自 receive()，同一个 socket 上的帧会被抢掉。
//
//  用法：
//    ./vcm_app                 # 默认 vcan0 + config/vehicle.json
//    ./vcm_app vcan1 config/vehicle.json
// ============================================================

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "vcm/CanDispatcher.hpp"
#include "vcm/IsoTpReceiver.hpp"
#include "vcm/SignalMonitor.hpp"
#include "vcm/VehicleState.hpp"
#include "vcm/isotp_sender.hpp"
#include "vcm/logger.hpp"
#include "vcm/signal_database.hpp"
#include "vcm/socketcan_driver.hpp"
#include "vcm/Task_Scheduler.hpp"
#include "vcm/uds_server.hpp"

namespace {

std::atomic<bool> g_running{true};

void onSignal(int) { g_running.store(false, std::memory_order_relaxed); }

constexpr uint32_t kUdsRxId = 0x7E0;   // ECU 收：请求帧 + 流控帧都在这个 ID 上
constexpr uint32_t kUdsTxId = 0x7E8;   // ECU 发：响应帧

constexpr uint16_t kDidVin = 0xF190;        // VIN
constexpr uint16_t kDidPartNumber = 0xF187; // 零件号

}  // namespace

int main(int argc, char** argv) {
    const std::string ifname = (argc > 1) ? argv[1] : "vcan0";
    const std::string json_path = (argc > 2) ? argv[2] : "config/vehicle.json";

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    // ---------------- 1) 配置：DBC 导出的 JSON ----------------
    SignalDatabase db;
    if (!db.load(json_path)) {
        LOG_ERROR("加载信号配置失败: " + json_path);
        return 1;
    }
    LOG_INFO("已加载 " + std::to_string(db.getMessageIds().size()) + " 条报文");

    // ---------------- 2) 硬件：真实 SocketCAN ----------------
    SocketCANDriver driver;
    if (!driver.open(ifname)) {
        LOG_ERROR("打开 CAN 接口失败: " + ifname);
        return 1;
    }
    LOG_INFO("已打开接口 " + ifname);

    // ★ 内核层过滤：只让关心的 ID 进 userspace。
    //   loadFiltersFromFile 是 CanSocket 专属能力，走 SocketCANDriver::raw() 逃生舱；
    //   ICanDriver 接口不为此扩容（否则抽象就漏了）。
    //   失败不致命：socket 保持默认“全收”，只降级不改行为。
    const std::string filter_path = "config/filters.txt";
    if (driver.raw().loadFiltersFromFile(filter_path)) {
        LOG_INFO("已加载 CAN 接收过滤器: " + filter_path);
    } else {
        LOG_WARNING("过滤器加载失败（" + filter_path + "），降级为接收全总线");
    }

    // ---------------- 3) 收帧分发器 + 状态黑板 ----------------
    CanDispatcher dispatcher(driver);
    VehicleState state;
    SignalMonitor monitor(db, state);

    // ---------------- 4) UDS 协议栈 ----------------
    // 注意：ISO-TP 的收发两端共用同一个 0x7E0 通道。
    //   接收方要的请求帧、发送方等流控帧，都在 0x7E0 上；
    //   如果各建一个通道，两条队列由同一个 main 线程顺序消费，行为相同但多一份拷贝，
    //   共用刚好对应"同一个物理链路"的语义。
    auto uds_ch = dispatcher.createChannel(kUdsRxId);
    IsoTpReceiver receiver(*uds_ch, kUdsRxId, kUdsTxId);
    IsoTpSender sender(*uds_ch, kUdsTxId, kUdsRxId);
    UdsServer server(sender, receiver);

    // 示例 DID：DIAG 里 0x22 读 VIN / 零件号
    const std::string vin = "VCMLZH0012345678X";   // 17 位
    server.registerReadDID(kDidVin, [vin] {
        return std::vector<uint8_t>(vin.begin(), vin.end());
    });
    const std::string part_no = "VCM-001";
    server.registerReadDID(kDidPartNumber, [part_no] {
        return std::vector<uint8_t>(part_no.begin(), part_no.end());
    });

    // ---------------- 5) 启动 ----------------
    monitor.attach(dispatcher);   // 按报文 ID 注册解码回调（内部缓存 findSignal 指针）
    dispatcher.start(10);         // 10ms 空闲超时
    LOG_INFO("收帧循环已启动");

    // ★ 让 TaskScheduler 在【外部】驱动 UdsServer::poll()，与 test_Uds_server.cpp:51 一致。
    //   UdsServer 内部依然不认识调度器，接口零改动；调度器只负责"什么时候调 poll"。
    //   周期任务执行超时会顺延到 now+period 而非补跑（Task_Scheduler.cpp:221），
    //   所以 poll 偶尔慢一轮不会背靠背堆积。
    TaskScheduler sched;
    constexpr int kPollPeriodMs = 10;
    sched.runEvery([&server] { server.poll(kPollPeriodMs); }, kPollPeriodMs, 10);
    sched.start();
    LOG_INFO("UDS 调度器已启动（10ms 周期）");

    // ---------------- 6) 主循环 ----------------
    auto last_report = std::chrono::steady_clock::now();
    while (g_running.load(std::memory_order_relaxed)) {
        // ★ 主线程不再碰 socket：UDS 轮询已经交给 sched 的 worker 线程（10ms 一轮）。
        //   这里只留打印和信号等待，20ms 一次的 sleep 比原来空转烧 CPU 更省。
        std::this_thread::sleep_for(std::chrono::milliseconds(20));

        const auto now = std::chrono::steady_clock::now();
        if (now - last_report >= std::chrono::seconds(1)) {
            last_report = now;
            std::ostringstream oss;
            oss << "帧: 收=" << dispatcher.receivedCount()
                << " 分发=" << dispatcher.dispatchedCount()
                << " 信号数=" << state.size();
            if (auto v = state.get("Speed")) oss << " | Speed=" << v->value << " km/h";
            if (auto v = state.get("Temp")) oss << " | Temp=" << v->value << " degC";
            LOG_INFO(oss.str());
        }
    }

    // ---------------- 7) 收尾 ----------------
    LOG_INFO("收到退出信号，正在停止...");
    // ★ 顺序不能反：先 join 调度器，保证没人再调 server.poll()，
    //   否则 server 析构里的 shutdown() 读 peding_ 会与 scheduler 线程竞争。
    sched.stop();
    dispatcher.stop();   // join 收帧线程
    driver.close();
    LOG_INFO("已退出");
    return 0;
}
