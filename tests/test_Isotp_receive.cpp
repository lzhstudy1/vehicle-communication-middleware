#include<gtest/gtest.h>
#include<vcm/IsoTpReceiver.hpp>
#include<vcm/socketcan_driver.hpp>      // 测试要真实驱动，显式换成适配器（CanSocket 不再直接传给 ISO-TP）
#include<thread>
#include<chrono>
#include<vcm/can_frame.hpp>
#include<vcm/isotp_sender.hpp>

class TestIsoTpReceive : public :: testing ::Test{
    protected:
    SocketCANDriver tx_socket;
    SocketCANDriver rx_socket;

    void SetUp(){
        ASSERT_TRUE(tx_socket.open("vcan0"));
        ASSERT_TRUE(rx_socket.open("vcan0"));
    }
};

//------1.单帧接收----
TEST_F(TestIsoTpReceive, SingleFrameReceive){
    IsoTpReceiver receiver(rx_socket,0x7F0,0x7F8);
    std::vector<uint8_t> payload(10,0);
    std::thread sender([this]{
        CanFrame frame{0};
        frame.id = 0x7F0;
        frame.dlc = 8;
        frame.data[0] = 0x03;
        frame.data[1] = 0x01;
        frame.data[2] = 0x02;
        frame.data[3] = 0x03;
        tx_socket.send(frame);
    });
     
    ASSERT_TRUE(receiver.receive(payload,1000));
    ASSERT_EQ(payload.size(),3);
    
    if(receiver.getState() == IsoTpReceiver::State::Done){
        ASSERT_EQ(payload[0],1);
        ASSERT_EQ(payload[1],2);
        ASSERT_EQ(payload[2],3);
    }
    sender.join();
}

//------2.多帧接收-----
TEST_F(TestIsoTpReceive,ReceiveMutiFrame){
    IsoTpReceiver receiver(rx_socket,0x7E0,0x7E8);
    std::vector<uint8_t> payload(12,0);
    std::thread sender([this] { 
        CanFrame frame{};
        frame.id = 0x7E0;
        frame.dlc = 8;
        frame.data[0] = 0x10;
        frame.data[1] = 0x0C;
        for(int i = 2;i < 8; i++){
           frame.data[i] = ((uint8_t)(i - 1));
        }
        tx_socket.send(frame);

        CanFrame fc{};
        if(tx_socket.receive(fc,500)){
            EXPECT_EQ(fc.data[0],0x30);
        }
        frame.data[0] = 0x21; 
        for(int i=1; i<7; i++) frame.data[i] = 0x22; 
        tx_socket.send(frame);
    });
     
     ASSERT_TRUE(receiver.receive(payload,1000));
     
     ASSERT_EQ(payload.size(),12);
     ASSERT_EQ(receiver.getState(),IsoTpReceiver::State::Done);
     sender.join();
}

//------3.SN错误检测----
TEST_F(TestIsoTpReceive,SNWrongTest){
    // 注意：7E0 / 7E8 不是十六进制！在 C++ 里它们是“7×10^0 / 7×10^8”这种科学计数法浮点字面量，
    // 隐式转成 uint32_t 后 rx_id_ 变成 7，帧因为 id 不匹配被全部丢弃。必须写 0x7E0。
    IsoTpReceiver receiver(rx_socket,0x7E0,0x7E8);
    std::vector<uint8_t> payload(20,0);

    std::thread sender([this]{
        CanFrame frame{};
        frame.id = 0x7E0;      // 原来漏设：id=0 的帧永远匹配不上
        frame.dlc = 8;         // 原来漏设：dlc=0 发出去是 0 字节帧
        frame.data[0] = 0x10;
        frame.data[1] = 0x14;
        for(int i = 2; i < 8;i++){
            frame.data[i] = ((uint8_t)(i - 1));
        }
        tx_socket.send(frame);

        CanFrame fc{};
        if(tx_socket.receive(fc,500)){
            EXPECT_EQ(fc.data[0],0x30);
        }
        frame.data[0] = 0x22;   // SN=2，但期望 1 -> 协议错误
        for(int i = 1; i <= 7;i++) frame.data[i] = 0x22;
        tx_socket.send(frame);
    });
    bool success = receiver.receive(payload,1000);
    
    EXPECT_FALSE(success);
    sender.join();              // 先 join 再断言：避免 ASSERT 失败时线程析构导致 std::terminate
    EXPECT_TRUE(payload.empty());
    ASSERT_EQ(receiver.getState(),IsoTpReceiver::State::Error);
}

//------4.溢出保护----
TEST_F(TestIsoTpReceive,OverFlowProduce){
    IsoTpReceiver receiver(rx_socket,0x7E0,0x7E8);
    std::thread sender([this]{
        CanFrame frame{};
        frame.id = 0x7E0;
        frame.dlc = 8;
        frame.data[0] = 0x12;   // FF，总长 0x258 = 600 > 512 -> 溢出
        frame.data[1] = 0x58;
        tx_socket.send(frame);
        
        CanFrame fc{};
        if(tx_socket.receive(fc,500)){
            EXPECT_EQ(fc.data[0],0x32);   // FC overflow
        }
    });
    std::vector<uint8_t> out_payload;
    bool success = receiver.receive(out_payload,1000);
    
    EXPECT_FALSE(success);
    sender.join();
    ASSERT_EQ(receiver.getState() , IsoTpReceiver::State::Error);
}

//----5.接收超时-----
// 语义已澄清："本轮预算用完" != "协议错误"。
// 多帧收到一半、下一个 CF 还没来，接收器应停在 WaitCF 等下一次调用接着收（可续传），
// 只有 N_Cr(1000ms) 到了还没等到 CF 才会被打成 Error。
TEST_F(TestIsoTpReceive,ReceiverTimeout){
    IsoTpReceiver receiver(rx_socket,0x7E0,0x7E8);
    std::thread sender([this] { 
        CanFrame frame{};
        frame.id = 0x7E0;
        frame.dlc = 8;
        frame.data[0] = 0x10;
        frame.data[1] = 0x0C;
        for(int i = 2;i < 8; i++){
           frame.data[i] = ((uint8_t)(i - 1));
        }
        tx_socket.send(frame);
    });
     std::vector<uint8_t> out_payload;
     bool success = receiver.receive(out_payload,10);
     EXPECT_FALSE(success);
     sender.join();
     // 200ms 预算用完时 N_Cr(1000ms) 还没到：停在 WaitCF，状态保留，下次调用继续收
     ASSERT_EQ(receiver.getState() , IsoTpReceiver::State::WaitCF);
}

//-----6端到端测试
TEST_F(TestIsoTpReceive,EndToEnd){
    IsoTpReceiver receiver(rx_socket,0x7E0,0x7E8);
    IsoTpSender sender(tx_socket,0x7E0,0x7E8);

    std::vector<uint8_t> payload(20,0xAA);
    std::thread sender_thread([&]{
        EXPECT_TRUE(sender.send(payload,1000));
    });
    std::vector<uint8_t> out_payload;
    ASSERT_TRUE(receiver.receive(out_payload,2000));
    EXPECT_EQ(out_payload.size(),20);
    EXPECT_EQ(payload,out_payload);
    sender_thread.join();
}