// ---------------------------------------------------------------------------
// UdsServer 行为测试（只测协议逻辑，不测线程模型本身）
//
// 驱动方式：TaskScheduler 每 10ms 调一次 UdsServer::poll()，与 app/main.cpp 完全一致。
//
// 早期版本每个用例自己写：
//     std::thread ecu_thread([&]{ server.processLoop(); });
//     ... 发请求、收响应 ...
//     server.stop(); ecu_thread.join();
// 问题有三个：
//   1) processLoop 内部 receive(500) 阻塞，用例对时序敏感，慢且容易相互影响；
//   2) 每个用例都要手动 stop + join，漏写就是线程泄漏，跑完还可能访问已析构对象；
//   3) 驱动方式和生产代码不一致 —— 用线程手搭测过了，也不代表调度器驱动下是对的。
//
// 现在：一个 fixture 打开两个 socket、建好 ISO-TP 两端、建好 server、起一个调度器。
// 用例体只剩"发请求 -> 断言响应"，没有任何线程管理代码。
// ---------------------------------------------------------------------------

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "vcm/IsoTpReceiver.hpp"
#include "vcm/Task_Scheduler.hpp"
#include "vcm/can_socket.hpp"
#include "vcm/isotp_sender.hpp"
#include "vcm/uds_server.hpp"

namespace {

constexpr uint32_t kReqId  = 0x7E0;   // 诊断仪 -> ECU
constexpr uint32_t kRespId = 0x7E8;   // ECU -> 诊断仪

constexpr int kPollMs       = 10;     // 调度周期
constexpr int kPollPriority = 10;     // 诊断收帧优先级最高
constexpr int kTimeoutMs    = 1000;   // 单次收发超时

}  // namespace

class UdsServerTest : public ::testing::Test {
protected:
    CanSocket ecu_socket;
    CanSocket tester_socket;

    std::unique_ptr<IsoTpSender>   ecu_tx;
    std::unique_ptr<IsoTpReceiver> ecu_rx;
    std::unique_ptr<UdsServer>     server;
    std::unique_ptr<TaskScheduler> sched;

    void SetUp() override {
        ASSERT_TRUE(ecu_socket.open("vcan0"));
        ASSERT_TRUE(tester_socket.open("vcan0"));
        // ECU 只关心 0x7E0：诊断请求帧 + 自己发多帧响应时收到的 FC 帧都在这条 ID 上
        ASSERT_TRUE(ecu_socket.setFilter(kReqId, 0x7FF));

        ecu_tx = std::make_unique<IsoTpSender>(ecu_socket, kRespId, kReqId);
        ecu_rx = std::make_unique<IsoTpReceiver>(ecu_socket, kReqId, kRespId);
        server = std::make_unique<UdsServer>(*ecu_tx, *ecu_rx);

        // 生产代码里由 main 注册 poll()，这里原样复刻
        sched = std::make_unique<TaskScheduler>();
        sched->runEvery([this]{ server->poll(kPollMs); }, kPollMs, kPollPriority);
        sched->start();
    }

    void TearDown() override {
        // 先停调度器（内部 join，保证 worker 已经退出），之后没人再碰 server。
        // 注意：这里不再调用 server->stop() —— "谁在驱动" 只由调度器决定，
        // 这也是后续可以删掉 UdsServer::stop()/is_running 的前提。
        if (sched) sched->stop();
    }

    // 诊断仪侧：发一条请求，读一条响应
    std::vector<uint8_t> request(const std::vector<uint8_t>& req, int timeout_ms = kTimeoutMs) {
        IsoTpSender tx(tester_socket, kReqId, kRespId);
        EXPECT_TRUE(tx.send(req, timeout_ms)) << "请求发送失败";

        IsoTpReceiver rx(tester_socket, kRespId, kReqId);
        std::vector<uint8_t> resp;
        rx.receive(resp, timeout_ms);
        return resp;
    }

    static uint32_t VectorToInt32(const std::vector<uint8_t>& req) {
        return (static_cast<uint32_t>(req[2]) << 24) |
               (static_cast<uint32_t>(req[3]) << 16) |
               (static_cast<uint32_t>(req[4]) << 8)  |
                static_cast<uint32_t>(req[5]);
    }

    static void Int32_ToVector(uint32_t num, std::vector<uint8_t>& req) {
        req.push_back(static_cast<uint8_t>(num >> 24));
        req.push_back(static_cast<uint8_t>(num >> 16));
        req.push_back(static_cast<uint8_t>(num >> 8));
        req.push_back(static_cast<uint8_t>(num));
    }

    int elapsed_ms(std::chrono::steady_clock::time_point start) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start
        ).count();
    }

    std::vector<uint8_t> rxOne(int timeout_ms){
        IsoTpReceiver rx(tester_socket, kRespId, kReqId);
        std::vector<uint8_t> resp;
        rx.receive(resp, timeout_ms);
        return resp;
    }
};

// ---- 1. 0x10 会话控制（正常）----
TEST_F(UdsServerTest, Handle_0x10_ExtendedSession) {
    auto resp = request({0x10, 0x03});

    ASSERT_GE(resp.size(), 2u);
    EXPECT_EQ(resp[0], 0x50);
    EXPECT_EQ(resp[1], 0x03);
    EXPECT_EQ(server->getSession(), UdsServer::Session::EXTENDED);
}

// ---- 2. 0x10 会话控制（长度错误）----
TEST_F(UdsServerTest, Handle_0x10_LengthError) {
    auto resp = request({0x10});

    ASSERT_EQ(resp.size(), 3u);
    EXPECT_EQ(resp[0], 0x7F);
    EXPECT_EQ(resp[1], 0x10);
    EXPECT_EQ(resp[2], 0x13);   
}

// ---- 3. 0x3E 保活 ----
TEST_F(UdsServerTest, Handle_0x3E_TesterPresent) {
     auto resp = request({0x10,0x03});

     for(int i = 0; i < 3; i++){
        auto r = request({0x3E,0x00});
        EXPECT_EQ(r.size(),2u);
        EXPECT_EQ(server->getSession(), UdsServer::Session::EXTENDED);
     }
}

// ---- 4. 0x22 读取存在的 DID（响应 20 字节，走多帧 FF/CF/FC）----
TEST_F(UdsServerTest, Handle_0x22_ReadValidDID) {
    const std::string fake_vin = "LSVAM4188E2100001";
    server->registerReadDID(0xF190, [fake_vin]() {
        return std::vector<uint8_t>(fake_vin.begin(), fake_vin.end());
    });

    auto resp = request({0x22, 0xF1, 0x90});

    ASSERT_EQ(resp.size(), 20u);
    EXPECT_EQ(resp[0], 0x62);
    EXPECT_EQ(resp[1], 0xF1);
    EXPECT_EQ(resp[2], 0x90);

    const std::string rx_vin(resp.begin() + 3, resp.end());
    EXPECT_EQ(rx_vin, fake_vin);

    std::vector<uint8_t> big(200,0xAA);
    server->registerReadDID(0xF1FF,[big](){return big;});
    auto r = request({0x22,0xF1,0xFF});
    EXPECT_EQ(r.size(),203u);
    EXPECT_EQ(r[0], 0x62);
    EXPECT_EQ(r[1], 0xF1);
    EXPECT_EQ(r[2], 0xFF);
    const std::vector<uint8_t> data(r.begin()+3, r.end());
    EXPECT_EQ(data, big);
}

// ---- 5. 0x22 读取不存在的 DID ----
TEST_F(UdsServerTest, Handle_0x22_InvalidDID) {
    auto resp = request({0x22, 0x12, 0x34});

    ASSERT_EQ(resp.size(), 3u);
    EXPECT_EQ(resp[0], 0x7F);
    EXPECT_EQ(resp[1], 0x22);
    EXPECT_EQ(resp[2], 0x31);   // requestOutOfRange
}

// ---- 6. 不支持的服务 ----
TEST_F(UdsServerTest, Handle_UnknownService) {
    auto resp = request({0x99});

    ASSERT_EQ(resp.size(), 3u);
    EXPECT_EQ(resp[0], 0x7F);
    EXPECT_EQ(resp[1], 0x99);
    EXPECT_EQ(resp[2], 0x11);   // serviceNotSupported
}

// ---- 7. 0x27 正常解锁流程 ----
TEST_F(UdsServerTest, Handle_0x27_normalUnlock) {
    // 故意用最简单的算法：key == seed，便于断言
    server->registerKeyAlgorithm(UdsServer::SecurityLevel::LEVEL_1,
                                 [](uint32_t seed){ return seed; });

    auto seed_resp = request({0x27, 0x01});
    ASSERT_FALSE(seed_resp.empty());
    ASSERT_EQ(seed_resp[0], 0x67);

    const uint32_t seed = VectorToInt32(seed_resp);
    std::vector<uint8_t> req_key = {0x27, 0x02};
    Int32_ToVector(seed, req_key);

    auto resp = request(req_key);
    ASSERT_FALSE(resp.empty());
    EXPECT_EQ(resp[0], 0x67);
    EXPECT_EQ(server->getLockMessage(), 1);   // 1 = LEVEL_1 已解锁
}

// ---- 8. 0x27 防爆破锁定 ----
TEST_F(UdsServerTest, Handle_0x27_Lockout) {
    server->registerKeyAlgorithm(UdsServer::SecurityLevel::LEVEL_1,
                                 [](uint32_t seed){ return seed ^ 0x1234; });

    // 连续 3 次错误 key（seed 已知，但故意把 key 算错）
    for (int i = 0; i < 3; ++i) {
        auto seed_resp = request({0x27, 0x01});
        ASSERT_FALSE(seed_resp.empty());
        const uint32_t seed = VectorToInt32(seed_resp);

        std::vector<uint8_t> req_key = {0x27, 0x02};
        Int32_ToVector(seed + 1, req_key);
        (void)request(req_key);
    }

    // 第 4 次请求种子应直接被锁定
    auto resp_lock = request({0x27, 0x01});
    ASSERT_EQ(resp_lock.size(), 3u);
    EXPECT_EQ(resp_lock[0], 0x7F);
    EXPECT_EQ(resp_lock[1], 0x27);
    EXPECT_EQ(resp_lock[2], 0x36);   
}

// ---- 9. S3 定时器超时降级 ----
TEST_F(UdsServerTest, Handle_S3Timeout) {
    server->registerKeyAlgorithm(UdsServer::SecurityLevel::LEVEL_3,
                                 [](uint32_t seed){ return seed; });
    auto resp = request({0x10, 0x03});
    ASSERT_GE(resp.size(), 2u);
    ASSERT_EQ(server->getSession(), UdsServer::Session::EXTENDED);

    auto seed_re = request({0x27,0x05});
    ASSERT_FALSE(seed_re.empty());
    
    const uint32_t seed = VectorToInt32(seed_re);
    std::vector<uint8_t> req_key = {0x27,0x06};
    Int32_ToVector(seed, req_key);
    auto  resp1 = request(req_key);

    std::this_thread::sleep_for(std::chrono::milliseconds(4500));
    EXPECT_EQ(server->getSecurityLevel(),UdsServer::SecurityLevel::LEVEL_3);
    EXPECT_EQ(server->getSession(), UdsServer::Session::EXTENDED);

    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    EXPECT_EQ(server->getSecurityLevel(),UdsServer::SecurityLevel::LEVEL_1);
    EXPECT_EQ(server->getSession(), UdsServer::Session::DEFAULT);
}

// ---- 10. 0x2E 正常写入（请求 20 字节，走多帧；需先解锁）----
TEST_F(UdsServerTest, Handle_0x2E_WriteValidDID) {
    // 用共享指针承载状态，避免回调持有栈变量的悬空引用
    auto st = std::make_shared<std::pair<bool, std::string>>(false, "00000000000000000");

    server->registerDIDWrite(0xF190, [st](const std::vector<uint8_t>& data) -> bool {
        if (st->first) return false;          // 模拟"当前车速非零，禁止刷写"
        if (data.size() != 17) return false;
        st->second = std::string(data.begin(), data.end());
        return true;
    });
    server->registerKeyAlgorithm(UdsServer::SecurityLevel::LEVEL_1,
                                 [](uint32_t seed){ return seed; });

    ASSERT_EQ(request({0x10, 0x03})[0], 0x50);

    auto seed_resp = request({0x27, 0x01});
    ASSERT_FALSE(seed_resp.empty());
    std::vector<uint8_t> req_key = {0x27, 0x02};
    Int32_ToVector(VectorToInt32(seed_resp), req_key);
    ASSERT_EQ(request(req_key)[0], 0x67);

    const std::string new_vin = "LSVAM4188E2100001";
    std::vector<uint8_t> write_req = {0x2E, 0xF1, 0x90};
    write_req.insert(write_req.end(), new_vin.begin(), new_vin.end());

    auto resp = request(write_req);
    ASSERT_FALSE(resp.empty());
    EXPECT_EQ(resp[0], 0x6E);
    EXPECT_EQ(st->second, new_vin);

    // 条件不满足 -> conditionsNotCorrect
    st->first = true;
    auto resp_fail = request(write_req);
    ASSERT_EQ(resp_fail.size(), 3u);
    EXPECT_EQ(resp_fail[0], 0x7F);
    EXPECT_EQ(resp_fail[2], 0x22);
}

// ---- 11. 0x2E 未解锁写入 ----
TEST_F(UdsServerTest, Handle_0x2E_WriteWithoutUnlock) {
    auto st = std::make_shared<std::pair<bool, std::string>>(false, "");
    server->registerDIDWrite(0xF190, [st](const std::vector<uint8_t>& data) -> bool {
        if (st->first) return false;
        if (data.size() != 17) return false;
        st->second = std::string(data.begin(), data.end());
        return true;
    });

    std::vector<uint8_t> req = {0x2E, 0xF1, 0x90};
    const std::string new_vin = "LSVAM4188E2100001";
    req.insert(req.end(), new_vin.begin(), new_vin.end());

    // 默认会话下直接写 -> securityAccessDenied
    auto resp = request(req);
    ASSERT_EQ(resp.size(), 3u);
    EXPECT_EQ(resp[0], 0x7F);
    EXPECT_EQ(resp[2], 0x33);
}

// ---- 12. 0x31 例程控制：启动 / 查结果 / 停止 ----
TEST_F(UdsServerTest, Handle_0x31_FanRoutine) {
    server->registerRouting(0x0203,
        [](uint8_t sub_func, const std::vector<uint8_t>&)
            -> std::optional<std::vector<uint8_t>> {
            if (sub_func == 0x01) {
                // {31 01 02 03} 本身不带参数，params 为空是正常的；
                // 带参数的写法是 {31 01 02 03 xx yy}，这里只验证 4 字节骨架响应
                return std::vector<uint8_t>{};   // 空结果
            }
            if (sub_func == 0x02) return std::vector<uint8_t>{};
            if (sub_func == 0x03) return std::vector<uint8_t>{0x00};
            return std::nullopt;
        });

    auto resp1 = request({0x31, 0x01, 0x02, 0x03});
    ASSERT_EQ(resp1.size(), 4u);
    EXPECT_EQ(resp1[0], 0x71);
    EXPECT_EQ(resp1[1], 0x01);

    auto resp2 = request({0x31, 0x03, 0x02, 0x03});
    ASSERT_EQ(resp2.size(), 5u);
    EXPECT_EQ(resp2[0], 0x71);
    EXPECT_EQ(resp2[1], 0x03);
    EXPECT_EQ(resp2[4], 0x00);

    auto resp3 = request({0x31, 0x02, 0x02, 0x03});
    ASSERT_FALSE(resp3.empty());
    EXPECT_EQ(resp3[0], 0x71);
    EXPECT_EQ(resp3[1], 0x02);
}

// ---- 13. 0x19 读 DTC / 0x14 清 DTC ----
TEST_F(UdsServerTest, handle_0x19_and_0x14) {
    server->getDtc().reportDtc(0x005662, 0x08);
    server->getDtc().reportDtc(0x00C100, 0x04);

    // 0x19 01 查数量
    auto resp_count = request({0x19, 0x01, 0x08});
    ASSERT_EQ(resp_count.size(), 4u);
    EXPECT_EQ(resp_count[0], 0x59);
    EXPECT_EQ(resp_count[1], 0x01);
    EXPECT_EQ(resp_count[3], 0x01);

    // 0x19 02 查列表（11 字节，走多帧）
    auto resp_list = request({0x19, 0x02, 0xFF});
    ASSERT_EQ(resp_list.size(), 11u);
    EXPECT_EQ(resp_list[0], 0x59);
    EXPECT_EQ(resp_list[1], 0x02);
    EXPECT_EQ(resp_list[2], 0xFF);
    EXPECT_EQ(resp_list[3], 0x00);
    EXPECT_EQ(resp_list[4], 0x56);
    EXPECT_EQ(resp_list[5], 0x62);
    EXPECT_EQ(resp_list[6], 0x08);
    EXPECT_EQ(resp_list[7], 0x00);
    EXPECT_EQ(resp_list[8], 0xC1);
    EXPECT_EQ(resp_list[9], 0x00);
    EXPECT_EQ(resp_list[10], 0x04);

    // 0x14 清除故障码
    auto resp_clear = request({0x14, 0xFF, 0xFF, 0xFF});
    ASSERT_EQ(resp_clear.size(), 1u);
    EXPECT_EQ(resp_clear[0], 0x54);

    // 清除后再查，应只剩 3 字节头
    auto resp_empty = request({0x19, 0x02, 0xFF});
    ASSERT_EQ(resp_empty.size(), 3u);
    EXPECT_EQ(resp_empty[0], 0x59);

    // NRC 长度校验
    auto resp_nrc19 = request({0x19, 0x02});
    ASSERT_EQ(resp_nrc19.size(), 3u);
    EXPECT_EQ(resp_nrc19[0], 0x7F);
    EXPECT_EQ(resp_nrc19[1], 0x19);
    EXPECT_EQ(resp_nrc19[2], 0x13);

    auto resp_nrc14 = request({0x14, 0xFF});
    ASSERT_EQ(resp_nrc14.size(), 3u);
    EXPECT_EQ(resp_nrc14[0], 0x7F);
    EXPECT_EQ(resp_nrc14[1], 0x14);
    EXPECT_EQ(resp_nrc14[2], 0x13);
}

// ---- 14. 0x27 错误 key -> NRC 0x35 ----
TEST_F(UdsServerTest, handle_0x27_NRC35) {
    server->registerKeyAlgorithm(UdsServer::SecurityLevel::LEVEL_1,
                                 [](uint32_t seed){ return seed ^ 0x1234; });

    auto seed_resp = request({0x27, 0x01});
    ASSERT_FALSE(seed_resp.empty());
    ASSERT_EQ(seed_resp[0], 0x67);

    std::vector<uint8_t> req_key = {0x27, 0x02, 0x01, 0x02, 0x03, 0x04};
    auto resp = request(req_key);

    ASSERT_EQ(resp.size(), 3u);
    EXPECT_EQ(resp[0], 0x7F);
    EXPECT_EQ(resp[1], 0x27);
    EXPECT_EQ(resp[2], 0x35);   // invalidKey
}

// ----15 . Scheduler手动停止后，server是否也停止了----
TEST_F(UdsServerTest, SchedulerStop){

    auto st = std::make_shared<std::pair<bool, std::string>>(false, "00000000000000000");

    server->registerDIDWrite(0xF190, [st](const std::vector<uint8_t>& data) -> bool {
        if (st->first) return false;          // 模拟"当前车速非零，禁止刷写"
        if (data.size() != 17) return false;
        st->second = std::string(data.begin(), data.end());
        return true;
    });
    server->registerKeyAlgorithm(UdsServer::SecurityLevel::LEVEL_1,
                                 [](uint32_t seed){ return seed; });

    ASSERT_EQ(request({0x10, 0x03})[0], 0x50);

    auto seed_resp = request({0x27, 0x01});
    ASSERT_FALSE(seed_resp.empty());
    std::vector<uint8_t> req_key = {0x27, 0x02};
    Int32_ToVector(VectorToInt32(seed_resp), req_key);
    ASSERT_EQ(request(req_key)[0], 0x67);

    const std::string new_vin = "LSVAM4188E2100001";
    std::vector<uint8_t> write_req = {0x2E, 0xF1, 0x90};
    write_req.insert(write_req.end(), new_vin.begin(), new_vin.end());

    EXPECT_EQ(server->getSession(),UdsServer::Session::EXTENDED);
    sched->stop(); //手动停止

    std::this_thread::sleep_for(std::chrono::seconds(6));
    EXPECT_EQ(server->getSession(),UdsServer::Session::EXTENDED);//停止后状态定格但是恢复后会直接变成Default

    sched->start();
    auto resp = request(write_req);//尝试写入判断是否会变为defualt
    ASSERT_EQ(resp.size(), 3u);//无法写入说明停止后想要卡bug进入EXTENED的灾难被拒绝了
    ASSERT_EQ(resp[0], 0x7F);
    EXPECT_EQ(server->getSession(),UdsServer::Session::DEFAULT);
    EXPECT_EQ(resp[1], 0x2E);
    EXPECT_EQ(resp[2], 0x33);
        // 最有价值的一条：拒绝是"不执行"，不只是"不回 50"
    EXPECT_EQ(st->second, std::string("00000000000000000"))
    << "被拒绝的写入仍然落库了，说明先改状态后校验";

}

// ----16. 异步长任务是否成功回答0x78----
TEST_F(UdsServerTest,AsyncLongTask_Nrc78ThenFinalResponse){
   server->registerRouting(0x0203, [this](uint8_t, const std::vector<uint8_t>&) {
        server->executeAsyncTask(0x31, []() {
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            return std::vector<uint8_t>{0x71, 0x01, 0x02, 0x03};
        });
        return std::optional<std::vector<uint8_t>>{};  // 本次不立即应答
    });

    auto t0 = std::chrono::steady_clock::now();
    auto resp = request({0x31,0x01,0x02,0x03});//此时触发长任务
    //判断是否发送了NRC78
    ASSERT_EQ(resp.size(), 3u);
    EXPECT_EQ(resp[0], 0x7F); EXPECT_EQ(resp[1], 0x31); EXPECT_EQ(resp[2], 0x78);
    EXPECT_LT(elapsed_ms(t0), 100);

    auto t1 = std::chrono::steady_clock::now();
    auto resp1 = request({0x3E,0x00});//判断是否是异步执行而不是阻塞调度器
    EXPECT_EQ(resp1.size(), 2u);
    EXPECT_LT(elapsed_ms(t1), 100);//判断确实没有阻塞

    //判断发了几次0x78
    int nrc78 = 1;
    std::vector<uint8_t> final_resp;
    while (elapsed_ms(t0) < 3000) {
        auto f = rxOne(200);
        if (f.size() == 3 && f[0] == 0x7F && f[2] == 0x78) { ++nrc78; continue; }
        if (!f.empty()) { final_resp = f; break; }
    }
    EXPECT_EQ(nrc78, 1) << "0x78 重复发送，说明 last_nrc 没更新";//长任务执行
    ASSERT_FALSE(final_resp.empty());
    EXPECT_EQ(final_resp, (std::vector<uint8_t>{0x71, 0x01, 0x02, 0x03}));
    EXPECT_FALSE(server->hasPedingAsync());
}
