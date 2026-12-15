#pragma once
//
// SignalMonitor —— 把 CAN 帧翻译成 VehicleState 里的物理值。
//
// 第 21 周要求：收帧循环里不要每个信号都做一次字符串查找。
// 做法是在 attach() 时把每个报文的信号指针（SignalDatabase::findSignal 返回的
// const SignalInfo*）缓存下来，运行期只做位提取，零字符串/哈希。
//
// 指针稳定性：findSignal 指向 unordered_map 的元素，rehash 不会让元素指针失效，
// 本类与一份 SignalDatabase 绑定。
// 注意：不支持 reload —— dispatcher 的订阅回调捕获了 this，且 CanDispatcher
// 没有退订接口，Monitor 析构后回调会悬空。需要换配置时请整体重建
// （dispatcher.stop() -> 重建 db/monitor/dispatcher），而不是重调 db.load()。


#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

class CanDispatcher;
class SignalDatabase;
class VehicleState;
struct CanFrame;
struct SignalInfo;

class SignalMonitor {
public:
    SignalMonitor(const SignalDatabase& db, VehicleState& state)
        : db_(db), state_(state) {}

    // 把 db 里所有报文注册到 dispatcher。返回注册的报文数量。
    // 重复调用是 no-op（避免同一帧被解码两遍）。
    int attach(CanDispatcher& dispatcher);

    // 单帧解码入口：测试可以直接调它，不必起 dispatcher 线程。
    void onFrame(const CanFrame& frame);

    size_t messageCount() const { return by_msg_.size(); }

private:
    const SignalDatabase& db_;
    VehicleState& state_;
    bool attached_ = false;
    // 报文 ID -> 该报文的信号指针列表（attach 时一次性解析）
    std::unordered_map<uint32_t, std::vector<const SignalInfo*>> by_msg_;
};
