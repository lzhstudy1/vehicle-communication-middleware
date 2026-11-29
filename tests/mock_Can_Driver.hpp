#pragma once

#include "vcm/ICanDriver.hpp"
#include "vcm/can_frame.hpp"
#include<cstddef>
#include<chrono>
#include<deque>
#include<mutex>
#include<vector>
#include<condition_variable>

class MockCanDriver : public ICanDriver{
    public:
        bool open(const std::string&) override { return true;}

        void close() override {}

        bool setFilter(const CanFilter&) override {return true;}

        bool send(const CanFrame& frame) override {
            std::lock_guard<std::mutex> lock(mtx_);
            sent_.push_back(frame);
            return true;
        }

        bool receive(CanFrame& frame, int timeout_ms)override{//获取数据
            std::unique_lock<std::mutex> lock(mtx_);

            if(!cv_.wait_for(lock,std::chrono::milliseconds(timeout_ms),
                [this]{return !rx_.empty();})){
                    return false;
                }
            frame = rx_.front();
            rx_.pop_front();
            return true;
        }

        bool pushRx(const CanFrame& frame){//自定义投放数据
            {
                std::lock_guard<std::mutex> lock(mtx_);
                rx_.push_back(frame);
            }
            cv_.notify_one();
            return true;
        }

        std::vector<CanFrame> getSent() const{
            std::lock_guard<std::mutex> lock(mtx_);
            return sent_;
        }

        void clear(){
            std::lock_guard<std::mutex> lock(mtx_);
            sent_.clear();
            rx_.clear();
        }

        std::size_t Rxsize() const{
            std::lock_guard<std::mutex> lock(mtx_);
            return rx_.size();
        }
        
        private:
        mutable std::mutex mtx_;
        std::condition_variable cv_;
        std::deque<CanFrame> rx_;
        std::vector<CanFrame> sent_;//存储已发送的数据
};