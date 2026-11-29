// ============================================================
//  vcm_client.cpp —— VCM Tester 客户端
//  角色：诊断仪（tester）
//    发请求 → 0x7E0
//    收响应 → 0x7E8
//  对端：app/main.cpp（ECU：收 0x7E0 / 发 0x7E8）
//
//  用法：
//    ./vcm_client             # 默认 vcan0
//    ./vcm_client vcan1       # 指定接口（建议 demo 与单测用不同接口）
// ============================================================

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "vcm/socketcan_driver.hpp"
#include "vcm/can_frame.hpp"
#include "vcm/isotp_sender.hpp"
#include "vcm/IsoTpReceiver.hpp"

// ---------- 诊断地址 ----------
constexpr uint32_t TESTER_TX = 0x7E0;   // tester 发，ECU 收
constexpr uint32_t TESTER_RX = 0x7E8;   // ECU 发，tester 收

// ---------- NRC 字典 ----------
static const std::map<uint8_t, std::string> NRC_map = {
    {0x10, "一般拒绝"},
    {0x11, "服务不支持"},
    {0x12, "子功能不支持"},
    {0x13, "消息长度错误"},
    {0x21, "忙，稍后重试"},
    {0x22, "条件不满足"},
    {0x24, "请求顺序错误"},
    {0x31, "请求超出范围"},
    {0x33, "无权限（先进入扩展会话并解锁）"},
    {0x35, "无效密钥"},
    {0x36, "尝试次数超限，已锁定"},
    {0x78, "响应挂起"},
};

// ---------- 全局状态 ----------
static std::atomic<bool> g_running{true};       // 保活线程运行标志
static std::atomic<bool> g_in_extended{false};  // 是否处于扩展/编程会话
static std::atomic<bool> g_keep_on{true};       // 用户是否允许保活

// ============================================================
//  保活：共用 socket，但直接发"单帧原始报文"
//  不经过 IsoTpSender，避开它的状态机成员，天然无数据竞争。
//  （write() 对 CAN raw socket 是整帧原子的，多线程 send 安全）
// ============================================================
static void keepAliveLoop(ICanDriver& sock, int period_s) {
    while (g_running) {
        // 分片睡眠，方便 quit 时快速退出
        for (int i = 0; i < period_s * 10 && g_running; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (!g_running || !g_in_extended || !g_keep_on) continue;

        CanFrame f;                 // 3E 00 只有 2 字节，单帧足够
        f.id         = TESTER_TX;
        f.dlc        = 8;
        f.is_extended = false;
        f.is_rtr     = false;
        f.data[0]    = 0x02;        // PCI：单帧，长度 2
        f.data[1]    = 0x3E;        // SID：TesterPresent
        f.data[2]    = 0x00;        // 子功能：0x00 抑制肯定响应
        sock.send(f);
    }
}

// ============================================================
//  工具函数
// ============================================================
static std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

static std::string toLower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// "10 03" / "0x10 0x03" → {0x10, 0x03}
static bool parseHex(const std::string& s, std::vector<uint8_t>& out) {
    out.clear();
    std::istringstream ss(s);
    std::string tok;
    bool got = false;
    while (ss >> tok) {
        unsigned long v = 0;
        try {
            v = std::stoul(tok, nullptr, 16);
        } catch (...) {
            return false;               // 非法 token
        }
        if (v > 0xFF) return false;     // 超出一个字节
        out.push_back(static_cast<uint8_t>(v));
        got = true;
    }
    return got;
}

static void printHex(const std::vector<uint8_t>& v) {
    for (uint8_t b : v) {
        std::cout << std::hex << std::uppercase
                  << std::setw(2) << std::setfill('0')
                  << static_cast<int>(b) << ' ';
    }
    std::cout << std::dec << std::setfill(' ') << '\n';
}

// 只有 3 字节的 {7F, SID, NRC} 才是 NRC —— 原来的 size() > 3 永远不成立
static void printNRC(const std::vector<uint8_t>& r) {
    if (r.size() < 3 || r[0] != 0x7F) return;
    const uint8_t nrc = r[2];
    std::cout << "[NRC] 0x" << std::hex << std::uppercase
              << static_cast<int>(nrc) << std::dec;
    auto it = NRC_map.find(nrc);
    if (it != NRC_map.end()) std::cout << " (" << it->second << ")";
    std::cout << '\n';
}

static void printHelp() {
    std::cout << "命令：\n"
              << "  <十六进制报文>   如: 10 03 / 22 F1 90 / 19 02 FF\n"
              << "  unlock           自动完成 0x27：取种子 → 算 key → 发密钥\n"
              << "  ka on | ka off   开/关保活（关掉可演示 S3 超时降级）\n"
              << "  help             显示本帮助\n"
              << "  quit / exit      退出\n"
              << "示例序列：\n"
              << "  10 03                      进入扩展会话\n"
              << "  unlock                     安全解锁\n"
              << "  2E 01 00 11 22             写 DID 0x0100\n"
              << "  22 F1 90                   读 VIN（20 字节，走多帧）\n"
              << "  19 02 FF                   读 DTC 列表\n"
              << "  14 FF FF FF                清除 DTC\n"
              << "  ka off  → 等 6 秒 → 2E 01 00 11   验证 S3 掉回默认会话(7F 2E 33)\n"
              << std::endl;
}

// ============================================================
//  统一收发：一次 transact 完成"发请求 + 拿最终响应"
//  自动处理：
//    1) 保活引起的 7E 00 串扰（丢弃继续等）
//    2) 0x78 响应挂起（继续等最终响应）
// ============================================================
static bool transact(IsoTpSender& tx, IsoTpReceiver& rx,
                     const std::vector<uint8_t>& req,
                     std::vector<uint8_t>& resp) {
    if (!tx.send(req, 1000)) {
        std::cout << "[ERR] 发送失败（多帧未等到流控？）\n";
        return false;
    }

    for (int attempt = 0; attempt < 6; ++attempt) {
        if (!rx.receive(resp, 1000)) {
            std::cout << "[ERR] 等待响应超时\n";
            return false;
        }

        // 保活的肯定响应混进来了（我们自己发的 3E 除外）
        if (resp.size() == 2 && resp[0] == 0x7E && req[0] != 0x3E) {
            continue;
        }

        // 响应挂起：ECU 还在处理，继续等真正的结果
        if (resp.size() == 3 && resp[0] == 0x7F && resp[2] == 0x78) {
            std::cout << "[UDS] ECU 挂起 (0x78)，继续等待...\n";
            continue;
        }

        return true;
    }

    std::cout << "[ERR] 重试次数用尽，未拿到最终响应\n";
    return false;
}

// ============================================================
//  0x27 安全访问（LEVEL_1）：取种子 → seed ^ 0x12345678 → 发 key
//  注意：这个算法必须和 main.cpp 里 registerKeyAlgorithm(LEVEL_1) 一致
// ============================================================
static void cmdUnlock(IsoTpSender& tx, IsoTpReceiver& rx) {
    std::vector<uint8_t> r;

    // 1) 请求种子
    if (!transact(tx, rx, {0x27, 0x01}, r)) return;

    if (r.size() != 6 || r[0] != 0x67 || r[1] != 0x01) {
        std::cout << "[27] 取种子失败: ";
        printHex(r);
        printNRC(r);
        return;
    }

    const uint32_t seed = (static_cast<uint32_t>(r[2]) << 24) |
                          (static_cast<uint32_t>(r[3]) << 16) |
                          (static_cast<uint32_t>(r[4]) << 8)  |
                           static_cast<uint32_t>(r[5]);

    const uint32_t key = seed ^ 0x12345678u;   // 与 ECU 端 LEVEL_1 算法一致

    std::cout << "[27] seed=0x" << std::hex << std::uppercase << seed
              << " key=0x" << key << std::dec << '\n';

    std::vector<uint8_t> req = {
        0x27, 0x02,
        static_cast<uint8_t>(key >> 24),
        static_cast<uint8_t>(key >> 16),
        static_cast<uint8_t>(key >> 8),
        static_cast<uint8_t>(key)
    };

    // 2) 发送密钥
    if (!transact(tx, rx, req, r)) return;

    if (r.size() >= 2 && r[0] == 0x67 && r[1] == 0x02) {
        std::cout << "[27] 解锁成功\n";
    } else {
        std::cout << "[27] 解锁失败: ";
        printHex(r);
        printNRC(r);
    }
}

// ============================================================
int main(int argc, char** argv) {
    const std::string iface = (argc > 1) ? argv[1] : "vcan0";

    SocketCANDriver sock;
    if (!sock.open(iface)) {
        std::cerr << "[ERR] 打开 " << iface
                  << " 失败，请先执行 ./setup_vcan0.sh " << iface << "\n";
        return -1;
    }
    // 只收 ECU 的响应，屏蔽自己请求的回环帧（vcan 会把帧广播回本机所有 socket）
    sock.setFilter(CanFilter{TESTER_RX, 0x7FF});

    IsoTpSender   tx(sock, TESTER_TX, TESTER_RX);
    IsoTpReceiver rx(sock, TESTER_RX, TESTER_TX);

    std::thread ka_thread(keepAliveLoop, std::ref(sock), 3);

    std::cout << "===== VCM Tester 启动 (" << iface << ") =====\n";
    printHelp();

    std::string line;
    while (g_running && std::getline(std::cin, line)) {
        const std::string cmd = trim(line);
        if (cmd.empty()) continue;

        const std::string lower = toLower(cmd);

        if (lower == "quit" || lower == "exit") break;

        if (lower == "help") {
            printHelp();
            continue;
        }

        if (lower == "unlock") {
            cmdUnlock(tx, rx);
            continue;
        }

        if (lower == "ka on") {
            g_keep_on = true;
            std::cout << "[KA] 保活已开启\n";
            continue;
        }
        if (lower == "ka off") {
            g_keep_on = false;
            std::cout << "[KA] 保活已关闭\n";
            continue;
        }

        // 其余一律当十六进制报文
        std::vector<uint8_t> req;
        if (!parseHex(cmd, req)) {
            std::cout << "[ERR] 不是合法的十六进制报文（例：10 03）\n";
            continue;
        }

        std::vector<uint8_t> resp;
        if (!transact(tx, rx, req, resp)) continue;

        printHex(resp);
        printNRC(resp);

        // 会话跟踪：50 01 = 默认会话；50 02/03 = 编程/扩展会话
        if (resp.size() >= 2 && resp[0] == 0x50) {
            g_in_extended = (resp[1] != 0x01);
            std::cout << "[UDS] 当前会话: "
                      << (g_in_extended ? "扩展/编程" : "默认") << '\n';
        }

        // 0x22 读到的是 ASCII（如 VIN），顺手解码
        if (resp.size() > 3 && resp[0] == 0x62) {
            std::string ascii(resp.begin() + 3, resp.end());
            std::cout << "[ASCII] " << ascii << '\n';
        }
    }

    g_running = false;
    if (ka_thread.joinable()) ka_thread.join();

    std::cout << "===== VCM Tester 已退出 =====\n";
    return 0;
}
