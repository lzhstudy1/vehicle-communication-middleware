#include"vcm/IsoTpReceiver.hpp"
#include"vcm/can_frame.hpp"
#include<iostream>
#include<cstring>
#include<algorithm>
#include<chrono>

IsoTpReceiver::IsoTpReceiver(ICanDriver &can,uint32_t rx_id, uint32_t tx_id, int poll_slice_ms):
   can_(can),rx_id_(rx_id),tx_id_(tx_id),poll_slice_ms_(poll_slice_ms > 0 ? poll_slice_ms : 1){
        state_ = State::Idle;
}

void IsoTpReceiver::sendFlowControl(uint8_t fs,uint8_t bs,uint8_t stmin){
   CanFrame rx_frame;
   rx_frame.id = tx_id_;
   rx_frame.dlc = 8;
   rx_frame.data[0] = 0x30 | fs;
   rx_frame.data[1] = bs;
   rx_frame.data[2] = stmin;
   for(int i = 3; i < 8; i++){
    rx_frame.data[i] = 0x00;
   }
   can_.send(rx_frame);
}

void IsoTpReceiver::resetState(){
    total_length = 0;
    current_length = 0;
    expected_sn = 1;
    state_ = State::Idle;
}
bool IsoTpReceiver::receive(std::vector<uint8_t>& out_payload,int timeout_ms){
    if(timeout_ms == 0){
        std::cout<<"接收端的延时timeout_ms不合法不可为0";
        return false;
    }
    if(state_ == State::Done || state_ == State::Error){
        resetState();
    }
    out_payload.clear();
    auto start = std::chrono::steady_clock::now();
    const int budget = timeout_ms;
    CanFrame frame;

    while(1){
        auto now = std::chrono::steady_clock::now();
        const int cost = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count());
        int remaining = budget - cost;
        if(remaining <= 0) return false;

        if(state_ == State::WaitCF &&
           now - last_CF_time > std::chrono::milliseconds(kMaxNextCFTime)){
            state_ = State::Error;
            return false;
        }
            const int wait_ms = std::min(remaining, poll_slice_ms_);
            if(!can_.receive(frame,wait_ms))continue;
            if(frame.id != rx_id_) continue;
           
            uint8_t mes_type = frame.data[0] & 0xF0;
            if((mes_type == 0x00 || mes_type == 0x10) && state_ == State::WaitCF){
                resetState();          // 丢弃未完成的旧报文，按新报文处理
                state_ = State::Idle;
            }
             //接收单帧
            if(mes_type == 0x00 && state_ == State::Idle){
                int len = frame.data[0] & 0x0F;
                if(len > 7) {
                    state_ = State::Error;
                    return false;
                }
                out_payload.clear();
                out_payload.assign(frame.data + 1, frame.data + len + 1);
                state_ = State::Done;
                return true;
            }else if(mes_type ==0x10 && state_ == State::Idle){
                 const uint16_t raw_len = ((frame.data[0] & 0x0F) << 8) | frame.data[1];
                 if(raw_len < 8 || raw_len > MemoryPoolSize){
                     state_ = State::Error;
                      sendFlowControl(2,0,0);      // FC = Overflow
                     return false;
                }
                 total_length = raw_len;
               std::memcpy(buffer,&frame.data[2],6);
               current_length = 6;
               sendFlowControl(0,0,0);
               state_ = State::WaitCF;
               expected_sn = 1;
               // N_Cr 计时起点：从收到 FF 开始算“等下一个 CF 等多久”。
               // 不在这里赋值的话 last_CF_time 还是 epoch，下一轮循环立刻判超时，
               // 所有多帧报文都会在 FF 之后被打成 Error。
               last_CF_time = std::chrono::steady_clock::now();
            }else if(mes_type == 0x20 && state_ == State::WaitCF){
                uint8_t actual_sn = frame.data[0] & 0x0F;
                if(actual_sn != expected_sn){
                    
                    state_ = State::Error;
                    return false;
                }
                int remain = total_length - current_length;
                
                int copy_size = std::min(7,remain);
                std::memcpy(buffer + current_length,&frame.data[1],copy_size);
                current_length += copy_size;
                last_CF_time = std::chrono::steady_clock::now();   // 每收到一个 CF 就刷新 N_Cr

                expected_sn = static_cast<uint8_t>((expected_sn + 1) & 0x0F);
                if(current_length >= total_length){
                   out_payload.assign(buffer, buffer + total_length);
                    state_ = State::Done;
                    return true;
                }
            }  
    }
}