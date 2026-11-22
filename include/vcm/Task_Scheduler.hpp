#pragma once

#include"thread_safe_queue.hpp"
#include<map>
#include<unordered_map>
#include<mutex>
#include<atomic>
#include<condition_variable>
#include<functional>
#include<chrono>
#include<tuple>
#include<cstdint>
#include<exception>
#include<stdexcept>
#include<utility>
#include<thread>

class TaskScheduler{
    public:
    using TaskId = uint64_t;
    using TaskFnc = std::function<void()>;
    using ExceptionHandler = std::function<void(const std::exception_ptr&)>;
    using Clock = std::chrono::steady_clock;//获取单调时间
    using TimePoint = Clock::time_point;

    TaskScheduler() = default;
    ~TaskScheduler();

    //禁止拷贝构造与赋值：锁不能拷贝
    TaskScheduler(const TaskScheduler&) = delete;
    TaskScheduler& operator=(const TaskScheduler&) = delete;
    TaskScheduler(TaskScheduler&&) = delete;
    TaskScheduler& operator=(TaskScheduler&&) = delete;

    void start();
    void stop();
    //使用memory_order保证原子性，acquire保证读完前没有任何线程写
    bool isRunning()const noexcept{return running_.load(std::memory_order_acquire);};

    //返回 false = 拒收（调度器跑过又被 stop 了）。
    //但“从未 start() 时预提交”依旧接收并缓存，保证 SubmitBeforeStartIsNotLost 语义不变。
    bool submit(TaskFnc fn);
    TaskId runEvery(TaskFnc fn,std::uint32_t period_ms,int priority = 0);
    TaskId runAfter(TaskFnc fn,std::uint32_t delay_ms,int priority = 0);
    TaskId registerEvent(TaskFnc fn);
    bool triggerEvent(TaskId id);
    bool cancelTask(TaskId id);
    void setExceptionHandler(const ExceptionHandler& handler);

    private:
    struct TaskControlBlock{
        TaskId id_;
        TaskFnc fnc_;
        TimePoint next_exec_time{};
        std::uint32_t period_ms{};
        int priority_;
        bool periodic_{false};
    };

    using TimeKey = std::tuple<TimePoint,int,TaskId>;//设置比较等级：时间>优先级>任务id

    std::map<TimeKey,TaskControlBlock> timer_task_;//红黑树按等级排序
    std::unordered_map<TaskId,TimeKey> timer_index_;//哈希表支持反查找让查找删除从O(N) -> O(logN)
    std::unordered_map<TaskId,TaskFnc> event_task_;//事件任务表
    ThreadSafeQueue<TaskFnc> ready_event_;//使用线程安全队列控制准备好的任务
    
    // ===== 锁纪律（只有一把锁 mutex_）=====
    // 1) mutex_ 同时保护：timer_task_ / timer_index_ / event_task_ / exception_handler_ /
    //    worker_thread_ / stopping_ / next_task_id_，并且它就是 cv_ 的互斥量。
    // 2) 业务回调（invokeTask）和 condition_variable 的阻塞永远在 mutex_ 释放的状态下进行。
    // 3) cv_ 的 notify_* 一律在同一把锁的保护下发出，杜绝“worker 刚判完谓词、还没真正阻塞”时
    //    通知丢失导致的永久睡眠。
    // 4) join() 必须在锁外：否则 runLoop 拿不到锁，永远退不出循环 -> 自死锁。
    std::atomic<bool> running_{false};
    TaskId next_task_id_{1};
    std::condition_variable cv_;
    std::mutex mutex_;          // 唯一的一把锁
    bool stopping_{false};      // 由 mutex_ 保护：stop() 正在锁外 join 时为 true，用来挡住并发的 start()
    bool ever_started_{false};  // 由 mutex_ 保护：跑过一次后，再 submit() 就拒收
    std::thread worker_thread_;
    ExceptionHandler exception_handler_;
    
    void runLoop()noexcept;
    //保证安全执行任务使用try-catch捕获异常防止系统崩溃
    void invokeTask(const TaskFnc& fn)noexcept;
    //重新启动程序需要重新配置时间防止出现时间错乱
    void rebaseTimerLocked();
};