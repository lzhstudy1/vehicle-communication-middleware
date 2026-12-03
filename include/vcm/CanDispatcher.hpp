#pragma once
//
// CanDispatcher —— 全车唯一的"收帧点"。
//
// 为什么必须有它（第 21 周的核心设计）：
//   Raw socket 上的每一帧都只能被 read() 一次。IsoTpReceiver::receive() 内部是
//   `can_.receive(frame); if (frame.id != rx_id_) continue;` —— 它会把自己不关心
//   的帧直接从 socket 里吃掉。所以如果有两个线程各自 receive()，它们会互相抢帧，
//   谁都收不全。
//
//   解法：只让一个线程碰真实 socket（dispatcher 的 runLoop），收到一帧后按
//   (id & mask) 分发给订阅者。协议栈（ISO-TP/UDS）看到的不是真实 socket，而是
//   本文件提供的 CanChannel —— 一个"只包含自己那一段 ID"的虚拟驱动。
//
// 分层：
//   真实 socket (ICanDriver)
//        └─ CanDispatcher::runLoop()            ← 唯一 read() 的地方
//              ├─ CanChannel(0x7E0) ──────────> IsoTpReceiver / IsoTpSender
//              └─ subscribe(0x100..0x1FF) ────> SignalMonitor -> VehicleState

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "vcm/ICanDriver.hpp"
#include "vcm/can_frame.hpp"
#include "vcm/thread_safe_queue.hpp"

// ---------------------------------------------------------------------------
// CanChannel：某一个 ID 段的"虚拟驱动"。
//
// 它实现 ICanDriver，所以 IsoTpSender / IsoTpReceiver / UdsServer 一行都不用改。
// send() 直接转发给真实驱动；receive() 从 dispatcher 喂进来的队列里取。
// ---------------------------------------------------------------------------
class CanChannel : public ICanDriver {
public:
    CanChannel(ICanDriver& raw, uint32_t id, uint32_t mask,
               std::shared_ptr<ThreadSafeQueue<CanFrame>> queue)
        : raw_(raw), id_(id), mask_(mask), queue_(std::move(queue)) {}

    // 故意不碰真实驱动：真实 socket 由 CanDispatcher 拥有。
    // 如果这里去 open()，等于第二个组件又打开了同一块硬件。
    bool open(const std::string& ifname) override {
        ifname_ = ifname;
        open_.store(true, std::memory_order_release);
        return true;
    }

    // 关闭只停掉"取队列"这一路，不影响真实 socket。
    void close() override {
        open_.store(false, std::memory_order_release);
        queue_->stop();   // 唤醒正阻塞在 receive() 里的线程
    }

    bool send(const CanFrame& frame) override { return raw_.send(frame); }

    bool receive(CanFrame& frame, int timeout_ms) override {
        if (!open_.load(std::memory_order_acquire)) return false;
        if (timeout_ms <= 0) timeout_ms = 1;   // 0 表示"非阻塞"，队列用 1ms 近似
        return queue_->wait_and_pop(frame, timeout_ms);
    }

    // 过滤在 dispatcher 里做完了，这里无需再设。
    bool setFilter(const CanFilter&) override { return true; }

    uint32_t id() const { return id_; }
    uint32_t mask() const { return mask_; }

private:
    ICanDriver& raw_;
    uint32_t id_;
    uint32_t mask_;
    std::shared_ptr<ThreadSafeQueue<CanFrame>> queue_;
    std::atomic<bool> open_{true};
    std::string ifname_;
};

// ---------------------------------------------------------------------------
// CanDispatcher：只做"收 + 分发"，不做协议。
// ---------------------------------------------------------------------------
class CanDispatcher {
public:
    explicit CanDispatcher(ICanDriver& raw) : raw_(raw) {}
    ~CanDispatcher() { stop(); }

    CanDispatcher(const CanDispatcher&) = delete;
    CanDispatcher& operator=(const CanDispatcher&) = delete;

    // idle_timeout_ms 是 receive() 的超时。它决定了 stop() 最坏要等多久，
    // 也决定了空闲时线程多久醒一次。10ms 对 CAN 场景足够。
    void start(int idle_timeout_ms = 10);
    void stop();
    bool running() const { return running_.load(std::memory_order_acquire); }

    // 注册回调：帧 id 满足 (id & mask) == (sub.id & sub.mask) 就调用。
    // 回调在 dispatcher 线程里执行，必须短小（本项目里只做入队 / 位提取）。
    void subscribe(uint32_t id, uint32_t mask, std::function<void(const CanFrame&)> cb);

    // 便捷接口：给 ISO-TP/UDS 这类"要一个 ICanDriver"的组件用。
    std::unique_ptr<CanChannel> createChannel(uint32_t id, uint32_t mask = 0x7FFu);

    uint64_t receivedCount() const { return received_.load(std::memory_order_relaxed); }
    uint64_t dispatchedCount() const { return dispatched_.load(std::memory_order_relaxed); }

private:
    struct Subscription {
        uint32_t id = 0;
        uint32_t mask = 0;
        std::function<void(const CanFrame&)> cb;
    };

    void runLoop();

    ICanDriver& raw_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    int idle_timeout_ms_ = 10;

    mutable std::mutex subs_mtx_;
    std::vector<Subscription> subs_;

    std::atomic<uint64_t> received_{0};
    std::atomic<uint64_t> dispatched_{0};
};
