#include <gtest/gtest.h>

#include "mock_Can_Driver.hpp"
#include "vcm/can_frame.hpp"
#include "vcm/isotp_sender.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

// 可预测的 payload：第 i 字节 = 0xA0 + i，拆包串位时一眼看得出来
std::vector<uint8_t> makePayload(std::size_t n) {
    std::vector<uint8_t> p(n);
    for (std::size_t i = 0; i < n; ++i) {
        p[i] = static_cast<uint8_t>(0xA0 + i);
    }
    return p;
}

void pushFlowControl(MockCanDriver &mock, uint32_t rx_id, uint8_t bs, uint8_t stmin) {
    CanFrame fc;
    fc.id = rx_id;
    fc.dlc = 8;
    fc.data[0] = 0x30;   // FS = CTS(0)
    fc.data[1] = bs;
    fc.data[2] = stmin;
    mock.pushRx(fc);
}

}  // namespace

// -----1. 单帧：完全不碰 vcan，0 ms 完成 ----
TEST(IsoTpMockTest, SingleFrame_SentThroughMock) {
    MockCanDriver mock;
    IsoTpSender sender(mock, 0x7E0, 0x7E8);

    const std::vector<uint8_t> payload = {0x02, 0x10, 0x03};

    ASSERT_TRUE(sender.send(payload));
    EXPECT_EQ(sender.getState(), IsoTpSender::State::Done);

    const auto sent = mock.getSent();
    ASSERT_EQ(sent.size(), 1u) << "单帧只该发一帧";

    const CanFrame &f = sent[0];
    EXPECT_EQ(f.id, 0x7E0u);
    EXPECT_FALSE(f.is_extended);
    EXPECT_FALSE(f.is_rtr);
    EXPECT_EQ(f.dlc, 8);
    EXPECT_EQ(f.data[0], 0x03) << "SF 的 PCI 字节应该是数据长度";
    EXPECT_EQ(f.data[1], 0x02);
    EXPECT_EQ(f.data[2], 0x10);
    EXPECT_EQ(f.data[3], 0x03);
    for (int i = 4; i < 8; ++i) {
        EXPECT_EQ(f.data[i], 0x00) << "未用满的字节必须补 0，第 " << i;
    }
}

// ----- 2. 多帧 + 流控：证明 BS 真的生效 ------
// payload 40 字节 -> 1 个 FF(6 字节) + 5 个 CF(7,7,7,7,6)
// BS=4 意味着发完第 4 个 CF 必须停下来等第二个流控帧。
TEST(IsoTpMockTest, MultiFrame_BlockSizeRespected) {
    MockCanDriver mock;
    IsoTpSender sender(mock, 0x7E0, 0x7E8);

    const auto payload = makePayload(40);
    ASSERT_EQ(payload.size(), 40u);

    // 两个流控帧都要投：BS=4 会中途再等一次
    pushFlowControl(mock, 0x7E8, 4, 0);
    pushFlowControl(mock, 0x7E8, 4, 0);

    ASSERT_TRUE(sender.send(payload, 1000)) << "第二个流控帧没等到，说明 BS 没生效";
    EXPECT_EQ(sender.getState(), IsoTpSender::State::Done);

    const auto sent = mock.getSent();
    ASSERT_EQ(sent.size(), 6u) << "期望 1 个 FF + 5 个 CF";

    // ---- 首帧 ----
    EXPECT_EQ(sent[0].id, 0x7E0u);
    EXPECT_EQ(sent[0].data[0], 0x10) << "FF 的 PCI 高 4 位 = 1";
    EXPECT_EQ(sent[0].data[1], 40) << "FF 低 8 位 = 总长度";
    for (int i = 0; i < 6; ++i) {
        EXPECT_EQ(sent[0].data[2 + i], payload[static_cast<std::size_t>(i)])
            << "FF 第 " << i << " 个数据字节串位了";
    }

    // ---- 连续帧：序号 1..5 递增，数据连续 ----
    uint8_t want_seq = 1;
    std::size_t pos = 6;
    for (std::size_t k = 1; k < sent.size(); ++k) {
        EXPECT_EQ(sent[k].data[0], static_cast<uint8_t>(0x20 | (want_seq & 0x0F)))
            << "第 " << k << " 个 CF 的序号错";
        ++want_seq;

        const std::size_t n = std::min<std::size_t>(7, payload.size() - pos);
        for (std::size_t i = 0; i < n; ++i) {
            EXPECT_EQ(sent[k].data[1 + i], payload[pos + i])
                << "CF" << k << " 第 " << i << " 字节串位了";
        }
        pos += n;
    }
    EXPECT_EQ(pos, payload.size()) << "全部数据都该被发出去";

    // ---- 最关键的一条：两个流控帧都被消费掉了 ----
    
    EXPECT_EQ(mock.Rxsize(), 0u) << "发送端没在 BS 边界停下，BS 形同虚设";
}

// ------ 3. 流控超时：没人回 FC 必须失败，且不能发 CF -------
TEST(IsoTpMockTest, MultiFrame_FlowControlTimeout) {
    MockCanDriver mock;
    IsoTpSender sender(mock, 0x7E0, 0x7E8);

    const auto payload = makePayload(20);

    EXPECT_FALSE(sender.send(payload, 200)) << "没有流控帧居然返回了成功";
    EXPECT_EQ(sender.getState(), IsoTpSender::State::Error);

    const auto sent = mock.getSent();
    ASSERT_EQ(sent.size(), 1u) << "超时后不该再发任何 CF";
    EXPECT_EQ(sent[0].data[0], 0x10);
    EXPECT_EQ(sent[0].data[1], 20);
}

// --------4. 失败之后能重来  -------
TEST(IsoTpMockTest, RecoverAfterFlowControlTimeout) {
    MockCanDriver mock;
    IsoTpSender sender(mock, 0x7E0, 0x7E8);

    EXPECT_FALSE(sender.send(makePayload(20), 100));
    EXPECT_EQ(sender.getState(), IsoTpSender::State::Error);

    mock.clear();  
    pushFlowControl(mock, 0x7E8, 0, 0);
    EXPECT_TRUE(sender.send(makePayload(20), 500)) << "resetState() 没把状态清干净";
    EXPECT_EQ(sender.getState(), IsoTpSender::State::Done);
    EXPECT_EQ(mock.getSent().size(), 1u + 2u) << "20 字节 = 1 FF + 2 CF";
}
