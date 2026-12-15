#include "vcm/CanDispatcher.hpp"

#include <utility>

void CanDispatcher::start(int idle_timeout_ms) {
    if (running_.exchange(true, std::memory_order_acq_rel)) return;  // 已在跑，重复 start 是 no-op
    idle_timeout_ms_ = idle_timeout_ms > 0 ? idle_timeout_ms : 1;
    worker_ = std::thread([this] { runLoop(); });
}

void CanDispatcher::stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) return;
    if (worker_.joinable()) worker_.join();   // 最坏等 idle_timeout_ms 后 receive 超时返回
}

void CanDispatcher::subscribe(uint32_t id, uint32_t mask,
                              std::function<void(const CanFrame&)> cb) {
    // 契约：订阅表只在 start() 之前写。运行期 subscribe 会让 runLoop 的无锁
    // 遍历撞上 vector 的 realloc（UB）。这里用逻辑错误把它钉死，
    // 和 TaskScheduler::start() 对"已在运行时再 start"的处理保持一致。
    if (running_.load(std::memory_order_acquire)) {
        throw std::logic_error("CanDispatcher::subscribe() 必须在 start() 之前调用");
    }
    subs_.push_back(Subscription{id, mask, std::move(cb)});
}

std::unique_ptr<CanChannel> CanDispatcher::createChannel(uint32_t id, uint32_t mask) {
    // 队列用 shared_ptr 同时被 channel 和 lambda 持有：
    // 即使 channel 先析构，dispatcher 线程里的 lambda 也不会访问已经释放的队列。
    auto q = std::make_shared<ThreadSafeQueue<CanFrame>>();
    subscribe(id, mask, [q](const CanFrame& f) { q->push(f); });
    return std::make_unique<CanChannel>(raw_, id, mask, q);
}

void CanDispatcher::runLoop() {
    CanFrame frame;
    while (running_.load(std::memory_order_acquire)) {
        // 超时是常态（没帧可收），不计数、不报错
        if (!raw_.receive(frame, idle_timeout_ms_)) continue;
        received_.fetch_add(1, std::memory_order_relaxed);

        for (const auto& sub : subs_) {
            if ((frame.id & sub.mask) == (sub.id & sub.mask)) {
                sub.cb(frame);
                dispatched_.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
}
