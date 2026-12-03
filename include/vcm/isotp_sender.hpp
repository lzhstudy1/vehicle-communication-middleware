#pragma once 
#include <chrono>
#include<stdint.h>
#include"vcm/ICanDriver.hpp"
#include <vector>

class ICanDriver;

class IsoTpSender{
   public:
   // 第 22 周：fc_poll_slice_ms 是 waitFlowControl 里单次 receive 的阻塞粒度，
   // 原来写死 100。跟 IsoTpReceiver::poll_slice_ms 是同一个道理。
   IsoTpSender(ICanDriver& can_,uint32_t tx_id,uint32_t rx_id, int fc_poll_slice_ms = 100);
   IsoTpSender(const IsoTpSender &) = delete;
   IsoTpSender& operator=(const IsoTpSender &) = delete;
   bool send(const std::vector<uint8_t> &payload,int timeout_ms = 1000);

   enum class State{ 
   Idle,
   WaitFC,
   SendCF,
   Done,
   Error
};
  State getState() const{ return state_;}

   private:
   uint32_t tx_id;
   uint32_t rx_id;
   ICanDriver &can_;

   State state_ = State::Idle;
   
   uint8_t sequence_number = 1;//CF帧的序号
   uint8_t block_size = 0; //流控帧的分块大小
   uint8_t st_min = 0; //流控帧的最小间隔
   int block_count = 0; //当前块内发送帧数
   int total_length = 0; //总长度
   int sent_length = 0; //已发送长度
   int fc_poll_slice_ms_ = 100;   // 第 22 周新增：waitFlowControl 单次阻塞粒度

   void resetState();
   bool sendSingleFrame(const std::vector<uint8_t> &payload);
   bool sendFirstFrame(const std::vector<uint8_t> &payload);
   bool sendConsecutiveFrames(const std::vector<uint8_t> &payload,int timeout_ms);
   bool waitFlowControl(int timeout_ms);
};