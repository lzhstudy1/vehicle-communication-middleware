#include"vcm/Task_Scheduler.hpp"

namespace {
    constexpr std::uint32_t MaxEventPerCycle = 10;
}
TaskScheduler::~TaskScheduler(){
    stop();
}

void TaskScheduler::start(){
    std::lock_guard<std::mutex> lk(lifecycle_mtx_);
    bool expected = false;
    if(!running_.compare_exchange_strong(expected, true)) return;
    if(worker_thread_.joinable()) worker_thread_.detach();      // 理论不该发生，兜底
    { std::lock_guard<std::mutex> g(mutex_); rebaseTimerLocked(); }
    worker_thread_ = std::thread(&TaskScheduler::runLoop, this);
}

void TaskScheduler::stop(){
    if(!running_.exchange(false, std::memory_order_acq_rel)) return;
    cv_.notify_all();                                   // 先唤醒，别带锁
    std::unique_lock<std::mutex> lk(lifecycle_mtx_);
    if(!worker_thread_.joinable()) return;
    if(worker_thread_.get_id() == std::this_thread::get_id()){ worker_thread_.detach(); return; }
    std::thread t = std::move(worker_thread_);           // 先移出
    lk.unlock();                                        // 解锁再 join
    t.join();
}


void TaskScheduler::submit(TaskFnc fn){
    ready_event_.push(std::move(fn));
    cv_.notify_one();
}

TaskScheduler::TaskId TaskScheduler::runEvery(TaskFnc fn,std::uint32_t period_ms,int priority){
    if(period_ms == 0) period_ms = 1;
    TaskId id;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        id = next_task_id_++;
        const TimePoint due = Clock::now() + std::chrono::milliseconds(period_ms);
        const TimeKey key = {due,priority,id};
        timer_index_[id] = key;
        timer_task_.emplace(key,TaskControlBlock{id,std::move(fn),due,period_ms,priority,true});
    }
    cv_.notify_one();
    return id;
}

TaskScheduler::TaskId TaskScheduler::runAfter(TaskFnc fn,std::uint32_t delay_ms,int priority){
    TaskId id;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        id = next_task_id_++;
        const TimePoint due = Clock::now() + std::chrono::milliseconds(delay_ms);
        const TimeKey key = {due,priority,id};
        timer_index_[id] = key;
        timer_task_.emplace(key,TaskControlBlock{id,std::move(fn),due,0,priority,false});
    }
    cv_.notify_one();
    return id;
}

TaskScheduler::TaskId TaskScheduler::registerEvent(TaskFnc fn){
    std::lock_guard<std::mutex> lock(mutex_);
    TaskId id = next_task_id_++;
    event_task_[id] = std::move(fn);
     return id;
}

bool TaskScheduler::triggerEvent(TaskId id){
    TaskFnc fn;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = event_task_.find(id);
        if(it == event_task_.end()) return false;
        fn = it->second;
    }
    ready_event_.push(std::move(fn));
    cv_.notify_one();
    return true;
}

bool TaskScheduler::cancelTask(TaskId id){
    bool removed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = timer_index_.find(id);
        if (it != timer_index_.end()) {
            timer_task_.erase(it->second);
            timer_index_.erase(it);
            removed = true;
        } else {
            removed = event_task_.erase(id) > 0;
        }
    }
    cv_.notify_all();          // 锁外唤醒
    return removed;
}


void TaskScheduler::setExceptionHandler(const ExceptionHandler& h){
    std::lock_guard<std::mutex> lock(mutex_);
    exception_handler_ = h;
}

void TaskScheduler::invokeTask(const TaskFnc& fn) noexcept {
    try { if (fn) fn(); }
    catch (...) {
        ExceptionHandler h;
        { std::lock_guard<std::mutex> lock(mutex_); h = exception_handler_; }   // 锁内拷贝
        if (h) { try { h(std::current_exception()); } catch (...) {} }
    }
}


void TaskScheduler::runLoop(){
    std::unique_lock<std::mutex> lock(mutex_);
    while(running_.load(std::memory_order_acquire)){
        std::uint32_t handle = 0;
        TaskFnc fn;
        while(handle < MaxEventPerCycle && (ready_event_.try_pop(fn))){//发送正常任务
            ++handle;
            lock.unlock();
            invokeTask(fn);
            lock.lock();
            if(!running_.load(std::memory_order_acquire)) break;
        }
        //发送定时任务
        if(!timer_task_.empty()){
            auto it = timer_task_.begin();
            const TimePoint due = std::get<0>(it->first);//get<0>获取第一个元素

            if(due > Clock::now()){//没有到达处理时间先睡觉
                cv_.wait_until(lock,due,[this]{
                    return !running_.load(std::memory_order_acquire) || !ready_event_.empty();});
                continue;
            }
            auto node = timer_task_.extract(it);//搬走节点
            TaskControlBlock tcb = std::move(node.mapped());//赋值

            lock.unlock();
            invokeTask(tcb.fnc_);//执行
            lock.lock();
            //判断是否是周期的，重新计算next_exec_time，重新插入
            if(tcb.periodic_ && running_.load(std::memory_order_acquire)){

                auto it_index = timer_index_.find(tcb.id_);

                if(it_index != timer_index_.end()){

                    const auto period = std::chrono::milliseconds(tcb.period_ms);
                    TimePoint next = tcb.next_exec_time + period;
                    TimePoint now = Clock::now();

                    if(next <= now) next = now + period;//如果执行时间大于周期就选择等下次不能让别的任务饿死

                    tcb.next_exec_time = next;
                    const TimeKey key = {next,tcb.priority_,tcb.id_};
                    timer_index_[tcb.id_] = key;
                    timer_task_.emplace(key,std::move(tcb));

                }else{
                }
            }
            continue;
        }
        //没事睡觉
        cv_.wait(lock,[this]{
            return !running_.load(std::memory_order_acquire) ||
            !ready_event_.empty() || !timer_task_.empty();
        });
    }
}


void TaskScheduler::rebaseTimerLocked(){//重新计算时间
    
    if(timer_task_.empty()) return;
    const TimePoint now = Clock::now();
    std::map<TimeKey,TaskControlBlock> new_timer;
    for(auto& it : timer_task_){
        TaskControlBlock tcb = std::move(it.second);
        tcb.next_exec_time = tcb.periodic_ ? 
        now + std::chrono::milliseconds(tcb.period_ms) : now;
        const TimeKey key = {tcb.next_exec_time,tcb.priority_,tcb.id_};
        new_timer.emplace(key,std::move(tcb));
    }
        timer_task_ = std::move(new_timer);
        timer_index_.clear();
    for(auto& it : timer_task_){
        timer_index_[it.second.id_] = it.first;
    }
}