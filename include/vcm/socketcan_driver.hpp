#pragma once

#include "vcm/ICanDriver.hpp"
#include "vcm/can_socket.hpp"

#include <string>

// ICanDriver 的 SocketCAN 实现：把接口调用原样转发给 CanSocket。
//
// 这层存在的意义不是"加逻辑"，而是【依赖倒置的边界】：
//   - CanSocket 只负责 Linux socket 系统调用，不知道 ICanDriver 的存在；
//   - ISO-TP / UDS 只认识 ICanDriver，不知道 SocketCAN 的存在；
//   - 本类是两个世界的唯一接触点。
//
// 所以抽象不是"给 CanSocket 挂个基类"（那样 CanSocket 就被接口反向污染，
// 比如被迫多出 setFilter(CanFilter) 重载），而是"造一个薄适配器"。
class SocketCANDriver : public ICanDriver {
public:
    bool open(const std::string& ifname) override {
        return sock_.open(ifname);
    }

    void close() override {
        sock_.close();
    }

    bool send(const CanFrame& frame) override {
        return sock_.send(frame);
    }

    bool receive(CanFrame& frame, int timeout_ms) override {
        return sock_.receive(frame, timeout_ms);
    }

    bool setFilter(const CanFilter& filter) override {
        return sock_.setFilter(filter.id, filter.mask);
    }

    // 逃生舱：需要 CanSocket 专属能力（isOpen / setFilters / loadFiltersFromFile）时才用。
    // 接口层的代码不要碰它，否则抽象就漏了。
    CanSocket& raw() { return sock_; }

private:
    CanSocket sock_;   // 拥有一个真实 socket（RAII：析构自动 close）
};
