#pragma once
//
// VehicleState —— 解码后的整车信号快照，线程安全的"黑板"。
//
// 谁写：CanDispatcher 线程（经 SignalMonitor 调 update）。
// 谁读：main 的看门狗/日志线程、未来的诊断服务（0x22 读 DID 时取实时车速等）。
//
// 为什么用 shared_mutex 而不是普通 mutex：
//   读多写少（每个报文更新一次，但可能有多个读取方）。C++17 的
//   std::shared_mutex 允许并发读，写时独占。注意：单条写仍然要等所有读释放。
//
// 为什么存 count：调用方要判断"值有没有变过 / 变了多少次"，比时间戳更容易
// 做无锁轮询（测试里的延迟测量就靠它）。

// 为什么用普通 mutex 而不是 shared_mutex：
//   本类临界区只有几行（一次 map 查找 + 几个赋值），读并发带来的收益有限；
//   而 glibc 的 pthread_rwlock 默认【读优先】，当读者高频轮询（例如测试里
//   每 20µs 读一次）时，写者可能长时间抢不到锁。用普通 mutex 行为可预测。
//   （注：之前查到的 200ms 卡顿最后确认是“对空 optional 解引用”的测试 bug，
//    不是锁的问题；这里选普通 mutex 仍是因为它更简单、没有饥饿风险。）
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// 一个信号的最近一次快照
struct SignalValue {
    double value = 0.0;
    std::chrono::steady_clock::time_point stamp{};
    uint64_t count = 0;   // 该信号被更新过多少次（从 1 开始）
};

class VehicleState {
public:
    // when 默认取 now()；测试里可以传入自定义时间点。
    void update(const std::string& name, double value,
                std::chrono::steady_clock::time_point when =
                    std::chrono::steady_clock::now());

    std::optional<SignalValue> get(const std::string& name) const;
    bool has(const std::string& name) const;

    // 当前所有信号名（快照，按字典序，方便日志与测试稳定输出）
    std::vector<std::string> names() const;
    size_t size() const;

    void clear();

private:
    mutable std::mutex mtx_;
    std::unordered_map<std::string, SignalValue> values_;
};
