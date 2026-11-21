#include <csignal>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>
#include <optional>
#include <iostream>

#include "vcm/can_socket.hpp"
#include "vcm/isotp_sender.hpp"
#include "vcm/IsoTpReceiver.hpp"
#include "vcm/uds_server.hpp"
#include "vcm/DTC_Manager.hpp"
#include "vcm/logger.hpp"

constexpr uint32_t DIAG_REQ_ID  = 0x7E0; // ECU 要"收"的请求 ID
constexpr uint32_t DIAG_RESP_ID = 0x7E8; // ECU 要"发"的响应 ID

// 暴露给信号处理函数，用于 Ctrl+C 优雅退出
static UdsServer* g_ecu_server = nullptr;
static void onSignalStop(int) {
    if (g_ecu_server) g_ecu_server->stop();
}

static std::vector<uint8_t> ascii(const std::string& s) {
    return std::vector<uint8_t>(s.begin(), s.end());
}

int main() {
    vcm::logger::instance().setLevel(vcm::LogLevel::INFO);
    vcm::logger::instance().setConsoleOutput(true);
    LOG_INFO("ECU 服务端启动中...");

    CanSocket ecu_socket;
    if (!ecu_socket.open("vcan0")) {
        LOG_ERROR("vcan0 打开失败，请先执行 setup_vcan0.sh");
        return -1;
    }
    ecu_socket.setFilter(DIAG_REQ_ID, 0x7FF);

    IsoTpReceiver ecu_receiver(ecu_socket, DIAG_REQ_ID, DIAG_RESP_ID);
    
    IsoTpSender   ecu_sender  (ecu_socket, DIAG_RESP_ID, DIAG_REQ_ID);

    UdsServer ecu_server(ecu_sender, ecu_receiver);
    g_ecu_server = &ecu_server;

    // 注册回调（main 的核心职责）

    // (1) 读 DID —— client 敲 "22 F1 90" 会命中 0xF190 这条
    ecu_server.registerReadDID(0xF190, []{ return ascii("VCMDEMO0000000001"); }); // VIN，17 字节
    ecu_server.registerReadDID(0xF191, []{ return ascii("HW_1.0.0"); });           // 硬件版本
    ecu_server.registerReadDID(0xF192, []{ return ascii("SW_2.3.1"); });           // 软件版本

    // (2) 写 DID —— client 敲 "2E 01 00 <data...>"，返回 true 即回肯定响应 6E 01 00
    ecu_server.registerDIDWrite(0x0100, [](const std::vector<uint8_t>& data){
        
        LOG_INFO("收到 DID 0x0100 写入，长度 " + std::to_string(data.size()));
        return true; 
    });

    //LEVEL_1：简单算法（种子异或一个固定盐）
    ecu_server.registerKeyAlgorithm(
        UdsServer::SecurityLevel::LEVEL_1,
        [](uint32_t seed){ return seed ^ 0x12345678u; });
    // LEVEL_3：另一套算法
    ecu_server.registerKeyAlgorithm(
        UdsServer::SecurityLevel::LEVEL_3,
        [](uint32_t seed){ return (seed + 0x9E3779B9u) ^ 0x85EBCA6Bu; });

    ecu_server.registerRouting(0xFF00,
        [](uint8_t sub_fnc, const std::vector<uint8_t>& req_data)
            -> std::optional<std::vector<uint8_t>> {
            if (sub_fnc == 0x01) {          
                LOG_INFO("例程 0xFF00 启动，入参长度 " + std::to_string(req_data.size()));
                return std::vector<uint8_t>{0x00}; // 例程结果，会被包成 71 01 FF 00 00
            }
            if (sub_fnc == 0x03) {          // requestRoutineResults
                return std::vector<uint8_t>{0x01}; // 例程已完成
            }
            return std::nullopt;            // 其它子功能 -> 服务端回 0x12 子功能不支持
        });

    
    ecu_server.getDtc().reportDtc(0x920016,0x08); // 举例：一个故障码

    // ================= 常驻运行 =================
    // Ctrl+C / kill 时把 is_running 置 false，让 processLoop 退出
    std::signal(SIGINT,  onSignalStop);
    std::signal(SIGTERM, onSignalStop);

    std::cout << "----VCM ECU 服务端已就绪，等待 vcm_client 连接（Ctrl+C 退出）----\n";
    std::cout << "可测：10 01 / 3E 00 / 22 F1 90 / 2E 01 00 .. / 27 01 / 27 02 .. / 31 01 FF 00 / 19 02 FF / 14 FF FF FF\n";

    // processLoop() 会阻塞在这里：接收请求 -> 路由到 SID handler -> 命中上面的回调 -> 回响应
    ecu_server.processLoop();

    // 收尾
    ecu_server.stop();
    g_ecu_server = nullptr;
    LOG_INFO("ECU 服务端已停止");
    return 0;
}