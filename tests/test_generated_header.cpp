// 验证 DBC -> can_signals.hpp 的构建链路，并把它和 SignalDatabase 绑在一起对拍。
//
// 这层是编译期常量（can_signals.hpp），SignalDatabase 是运行期读 vehicle.json。
// 两条路径都从同一份 vehicle.dbc 派生，本文用测试保证它们不可能悄悄漂移。
#include <gtest/gtest.h>

#include "can_signals.hpp"
#include "vcm/signal_database.hpp"

#include <array>
#include <limits>
#include <string>

// ---------------------------------------------------------------- 生成器自身
// Speed: 0|16@1+ (0.01,0)
// 帧 {0x01,0x02} 小端 = 0x0201 = 513 -> 513 * 0.01 = 5.13
TEST(GeneratedHeaderTest, VehicleSpeedAnchor) {
    std::array<uint8_t, 8> d = {0x01, 0x02, 0, 0, 0, 0, 0, 0};
    EXPECT_EQ(can_signals::VehicleSpeed_Speed::unpack(d.data()), 5.13);
}

// Temp: 0|8@1+ (1,-40)
// 帧 {0x64} = 100 -> 100 * 1 + (-40) = 60
TEST(GeneratedHeaderTest, EngineTempAnchor) {
    std::array<uint8_t, 8> d = {0x64, 0, 0, 0, 0, 0, 0, 0};
    EXPECT_EQ(can_signals::EngineTemp_Temp::unpack(d.data()), 60.0);
}

// 生成的常量必须与 DBC 字面量一致（防"生成了但生成错了"）
TEST(GeneratedHeaderTest, ConstantsMatchDbc) {
    EXPECT_EQ(can_signals::VehicleSpeed_Speed::START_BIT, 0);
    EXPECT_EQ(can_signals::VehicleSpeed_Speed::LENGTH, 16);
    EXPECT_TRUE(can_signals::VehicleSpeed_Speed::IS_INTEL);
    EXPECT_FALSE(can_signals::VehicleSpeed_Speed::IS_SIGNED);
    EXPECT_EQ(can_signals::VehicleSpeed_Speed::MSG_ID, 0x100u);

    EXPECT_EQ(can_signals::EngineTemp_Temp::LENGTH, 8);
    EXPECT_EQ(can_signals::EngineTemp_Temp::FACTOR, 1.0);
    EXPECT_EQ(can_signals::EngineTemp_Temp::OFFSET, -40.0);
}

// ------------------------------------------------------- 新增：与运行期配置对拍
// 这是本文件的"集成"部分：生成头和 SignalDatabase 必须给出逐位相同的结果。
// 上一版这里写的是 db.unpack(&signal_name, &data)，两个参数类型都不对，
// 且 getSignalInfo("VehicleSpeed") 传的是报文名（信号名是 "Speed"）会返回空。
TEST(GeneratedHeaderTest, DriftAgainstSignalDatabase) {
    SignalDatabase db;
    const std::string json_path = std::string(TEST_DATA_DIR) + "/vehicle.json";
    ASSERT_TRUE(db.load(json_path)) << "load 失败: " << json_path;

    // findSignal 传"信号名"，返回可直接用于 unpack 的稳定指针
    const SignalInfo* speed = db.findSignal("Speed");
    const SignalInfo* temp = db.findSignal("Temp");
    ASSERT_NE(speed, nullptr) << "配置里找不到信号 Speed";
    ASSERT_NE(temp, nullptr) << "配置里找不到信号 Temp";

    // ---- 1) 常量一致性（含新增的 UNIT / MIN_VALUE / MAX_VALUE）----
    EXPECT_EQ(speed->start, can_signals::VehicleSpeed_Speed::START_BIT);
    EXPECT_EQ(speed->length, can_signals::VehicleSpeed_Speed::LENGTH);
    EXPECT_EQ(speed->factor, can_signals::VehicleSpeed_Speed::FACTOR);
    EXPECT_EQ(speed->offset, can_signals::VehicleSpeed_Speed::OFFSET);
    EXPECT_EQ(speed->min_num, can_signals::VehicleSpeed_Speed::MIN_VALUE);
    EXPECT_EQ(speed->max_num, can_signals::VehicleSpeed_Speed::MAX_VALUE);
    EXPECT_EQ(speed->unit, std::string(can_signals::VehicleSpeed_Speed::UNIT));

    EXPECT_EQ(temp->length, can_signals::EngineTemp_Temp::LENGTH);
    EXPECT_EQ(temp->factor, can_signals::EngineTemp_Temp::FACTOR);
    EXPECT_EQ(temp->offset, can_signals::EngineTemp_Temp::OFFSET);
    EXPECT_EQ(temp->min_num, can_signals::EngineTemp_Temp::MIN_VALUE);
    EXPECT_EQ(temp->max_num, can_signals::EngineTemp_Temp::MAX_VALUE);
    EXPECT_EQ(temp->unit, std::string(can_signals::EngineTemp_Temp::UNIT));

    // ---- 2) unpack：遍历 65536 种两字节帧，两条路径必须逐位相同 ----
    // 这里用 == 而不是 EXPECT_DOUBLE_EQ：要求完全相同的 double，
    // 容差比对会放过"算错一点点"的情况。
    long long unpack_diff = 0;
    for (int a = 0; a < 256; ++a) {
        for (int b = 0; b < 256; ++b) {
            std::array<uint8_t, 8> d = {(uint8_t)a, (uint8_t)b, 0, 0, 0, 0, 0, 0};
            unpack_diff += (*db.unpack(*speed, d) != can_signals::VehicleSpeed_Speed::unpack(d.data()));
            unpack_diff += (*db.unpack(*temp, d) != can_signals::EngineTemp_Temp::unpack(d.data()));
        }
    }
    EXPECT_EQ(unpack_diff, 0) << "unpack: 生成头与 SignalDatabase 结果不一致";

    // ---- 3) pack：同一物理值写进帧，两条路径产出的 8 字节必须完全相同 ----
    long long pack_diff = 0;
    for (int raw = 0; raw < 65536; raw += 97) {
        const double v = raw * speed->factor + speed->offset;  // 落在 raw 网格上
        std::array<uint8_t, 8> x{}, y{};
        const bool ok_gen = can_signals::VehicleSpeed_Speed::pack(v, x.data());
        const bool ok_db = db.pack(*speed, v, y);
        pack_diff += (ok_gen != ok_db) || (x != y);
    }
    EXPECT_EQ(pack_diff, 0) << "pack: 生成头与 SignalDatabase 产出的帧不一致";

    // ---- 4) pack -> unpack 往返（Temp 的整个合法 raw 范围 0..255）----
    for (int raw = 0; raw < 256; ++raw) {
        const double v = raw * temp->factor + temp->offset;
        std::array<uint8_t, 8> f{};
        ASSERT_TRUE(can_signals::EngineTemp_Temp::pack(v, f.data())) << "raw=" << raw;
        EXPECT_EQ(can_signals::EngineTemp_Temp::unpack(f.data()), v) << "raw=" << raw;
    }
}

// 新增：pack 的拒绝路径，保证非法输入不会偷偷改帧
TEST(GeneratedHeaderTest, PackRejectsOutOfRange) {
    std::array<uint8_t, 8> f;
    f.fill(0xAA);

    // 655.36 > MAX_VALUE(655.35)
    EXPECT_FALSE(can_signals::VehicleSpeed_Speed::pack(655.36, f.data()));
    // NaN 必须被挡（用 value >= MIN && value <= MAX 的写法才能挡住）
    EXPECT_FALSE(can_signals::VehicleSpeed_Speed::pack(
        std::numeric_limits<double>::quiet_NaN(), f.data()));

    // 被拒绝时不应该改动帧
    for (auto b : f) EXPECT_EQ(b, 0xAA);
}
