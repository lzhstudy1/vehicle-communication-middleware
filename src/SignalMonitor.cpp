#include "vcm/SignalMonitor.hpp"

#include <algorithm>
#include <array>
#include <string>

#include "vcm/CanDispatcher.hpp"
#include "vcm/VehicleState.hpp"
#include "vcm/can_frame.hpp"
#include "vcm/signal_database.hpp"

int SignalMonitor::attach(CanDispatcher& dispatcher) {
    if (!attached_) {
        // 一次性把"报文 ID -> 信号指针"建好：之后每帧都只做位提取
        for (int id : db_.getMessageIds()) {
            std::vector<const SignalInfo*> sigs;
            for (const std::string& name : db_.getMessageNames(id)) {
                if (const SignalInfo* s = db_.findSignal(name)) sigs.push_back(s);
            }
            if (!sigs.empty()) {
                by_msg_.emplace(static_cast<uint32_t>(id), std::move(sigs));
            }
        }
        attached_ = true;
    }

    // 标准帧 11 位 ID，mask 用 0x7FF 表示"ID 完全相等"
    for (const auto& kv : by_msg_) {
        dispatcher.subscribe(kv.first, 0x7FFu,
                             [this](const CanFrame& f) { onFrame(f); });
    }
    return static_cast<int>(by_msg_.size());
}

void SignalMonitor::onFrame(const CanFrame& frame) {
    const auto it = by_msg_.find(frame.id);
    if (it == by_msg_.end()) return;

    // CanFrame::data 是 8 字节 + dlc；unpack 需要完整的 8 字节视图，
    // dlc 不足 8 的尾部按 0 处理（与 CAN 帧"未使用字节为 0"的约定一致）。
    std::array<uint8_t, 8> data{};
    const int n = std::min<int>(frame.dlc, 8);
    std::copy(frame.data, frame.data + n, data.begin());

    for (const SignalInfo* sig : it->second) {
        if (const auto v = db_.unpack(*sig, data)) {
            state_.update(sig->name, *v);
        }
    }
}
