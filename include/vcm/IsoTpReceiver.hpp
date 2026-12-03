#pragma once
#include<stdint.h>
#include"vcm/ICanDriver.hpp"
#include<vector>
#include<chrono>

class IsoTpReceiver{//接收方
    public:
        // 第 22 周：poll_slice_ms 从硬编码 100 抽成参数。
        // 它是 receive() 内部“每次最多阻塞多久”的粒度：越小→超时/停止响应越快，
        // CPU 唤醒越频繁；越大→CPU 省，但 stop 响应变慢。默认 100ms 保持原行为。
        IsoTpReceiver(ICanDriver& can_,uint32_t rx_id, uint32_t tx_id, int poll_slice_ms = 100);
        bool receive(std::vector<uint8_t>& out_payload, int timeout_ms = 1000);

        enum class State{
            Idle,
            WaitCF,
            Done,
            Error
        };
        State getState() const { return state_;}
        static constexpr int kMaxNextCFTime = 1000;

    private:
            static constexpr int MemoryPoolSize = 512;
            ICanDriver& can_;
            uint32_t rx_id_;
            uint32_t tx_id_;
            //rx_id我要接听什么标签的帧
            //tx_id 我发送的数据需要是id
            
            uint8_t buffer[MemoryPoolSize];//存放拼装的数据
            int total_length = 0;//总长度
            int current_length = 0;//已经发送的长度
            uint8_t expected_sn = 1;//期待的下一个连续帧的序号
            std::chrono::steady_clock::time_point last_CF_time;
            int poll_slice_ms_ = 100;   // 第 22 周新增：单次 receive 阻塞粒度

            void sendFlowControl(uint8_t fs,uint8_t bs,uint8_t stmin);
            void resetState();
            State state_ = State::Idle;
};