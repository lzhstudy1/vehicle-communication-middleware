#include"vcm/Task_Scheduler.hpp"

namespace {
    constexpr std::uint32_t MaxEventPerCycle = 10;
}
TaskScheduler::~TaskScheduler(){
    stop();
}

void TaskScheduler::stop(){
    std::thread victim;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        // [BUG-FIX 1] running_ 必须在 mutex_ 内改：worker 的 cv_ 谓词读的就是它。
        // 否则「worker 刚判完谓词、还没真正阻塞」的窗口里通知会丢，
        // 空闲路径的 cv_.wait 没有超时，join() 就会永远挂住。
        running_.store(false, std::memory_order_release);

        if(!worker_thread_.joinable()){          // 从未 start() 或已停干净
            cv_.notify_all();
            return;
        }
        if(worker_thread_.get_id() == std::this_thread::get_id()){
            // [BUG-FIX 2] 任务内部自停：既不能 join 自己，也不能 detach。
            // detach 后 worker 会在 ~TaskScheduler 之后还活着并继续访问 this -> UAF。
            // 这里只置标志、保留可 join 的句柄，交给外部线程（通常是析构函数）收尾。
            cv_.notify_all();
            return;
        }
        // [BUG-FIX 3] stopping_ 堵住“join 窗口”—— join 必须在锁外做（runLoop 要拿锁才能退出），
        // 那个窗口里如果没这个标志，另一线程的 start() 会看到 running_==false 且句柄已被移走，
        // 于是再起一个 worker，而旧 worker 看到 running_ 又变 true 会继续跑 -> 两个 worker。
        stopping_ = true;
        cv_.notify_all();                       // 锁内唤醒
        victim = std::move(worker_thread_);      // 句柄移出，全程在锁内
    }
    victim.join();                               // join 在锁外，否则自死锁

    std::lock_guard<std::mutex> lk(mutex_);
    stopping_ = false;
}

void TaskScheduler::start(){
    // [CHANGE] 只留一把锁：原来 start() 是 lifecycle_mtx_ -> mutex_，stop() 是 mutex_ -> lifecycle_mtx_
    // 两个方向，现在统一成 mutex_ 一个方向，彻底不会锁序反转。
    std::lock_guard<std::mutex> lk(mutex_);

    if(stopping_)
        throw std::logic_error("TaskScheduler::start(): 上一次 stop 仍在 join 中");
    if(running_.load(std::memory_order_acquire)) return;      // 已在跑：幂等
    if(worker_thread_.joinable())
        throw std::logic_error("TaskScheduler::start(): 上一次 start 未 stop，worker 仍存活");

    rebaseTimerLocked();                                     // 重启后重新对齐时间
    ever_started_ = true;
    running_.store(true, std::memory_order_release);
    try{
        // 新线程会先阻塞在 mutex_ 上，等本函数出作用域再开始跑，不会死锁
        worker_thread_ = std::thread(&TaskScheduler::runLoop, this);
    }catch(...){
        running_.store(false, std::memory_order_release);    // [BUG-FIX 4] 建线程失败要回滚，否则状态卡在 running
        throw;
    }
}

bool TaskScheduler::submit(TaskFnc fn){
    // 入队与唤醒都放在 mutex_ 内：runLoop 的谓词在 mutex_ 内检查 ready_event_，
    // 锁外 notify 存在丢了唤醒就睡死（put 已完成但 worker 已通过谓词）的窗口。
    // 锁序 mutex_ -> queue.mtx_，与 runLoop 里 try_pop 的顺序一致，不会锁序反转。
    {
        std::lock_guard<std::mutex> lk(mutex_);
        // [BUG-FIX 8] 跑过之后又 stop 了还不拒收的话，ready_event_ 会无界增长（无人消费）。
        // 但“从未 start() 就预提交”必须照旧接收，否则会破坏 SubmitBeforeStartIsNotLost。
        if(!running_.load(std::memory_order_acquire) && ever_started_) return false;
        ready_event_.push(std::move(fn));
        cv_.notify_one();
        return true;
    }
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
        cv_.notify_one();      // 锁内唤醒，避免新任务插入与 worker 入睡竞态
    }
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
        cv_.notify_one();      // 同上
    }
    return id;
}

TaskScheduler::TaskId TaskScheduler::registerEvent(TaskFnc fn){
    std::lock_guard<std::mutex> lock(mutex_);
    TaskId id = next_task_id_++;
    event_task_[id] = std::move(fn);
     return id;
}

bool TaskScheduler::triggerEvent(TaskId id){
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = event_task_.find(id);
    if(it == event_task_.end()) return false;
    ready_event_.push(it->second);   // 入队+唤醒同在 mutex_ 内，理由同 submit()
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
        cv_.notify_all();      // 锁内唤醒（谓词读的 timer_task_/timer_index_ 就是这把锁保护的）
    }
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


void TaskScheduler::runLoop() noexcept {
    // [BUG-FIX 9] 整个循环包在 try 里：定时器插入（emplace / operator[]）等操作会分配内存，
    // bad_alloc 之类的异常如果逃出线程函数，标准规定会直接 std::terminate（析构函数 noexcept）。
    // unique_lock 声明在 try 内部：栈展开时会先析构它释放锁，再进 catch，不会带着锁进 catch。
    try{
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
            // [BUG-FIX 5] 已请求停止就不再进行派发：原来 break 只跳出内层事件循环，
            // 会继续落到下面的定时任务分支，导致 stop() 之后还会跑业务代码。
            if(!running_.load(std::memory_order_acquire)) break;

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

                if(!running_.load(std::memory_order_acquire)){
                    // [BUG-FIX 6] 停止请求恰好在“执行中”到达：
                    // 周期任务挂回表里，交给 start() 的 rebaseTimerLocked() 重新对齐，
                    // 否则这个任务会从 timer_task_ 里永久消失（静默丢任务）；
                    // 一次性任务视为已执行完毕，清掉反查表残留。
                    if(tcb.periodic_){
                        const TimeKey key = {tcb.next_exec_time,tcb.priority_,tcb.id_};
                        timer_index_[tcb.id_] = key;
                        timer_task_.emplace(key,std::move(tcb));
                    }else{
                        timer_index_.erase(tcb.id_);
                    }
                    continue;
                }

                if(tcb.periodic_){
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
                        continue;
                    }
                    // 索引已被 cancelTask 摘走：说明执行期间被取消，走下面的清尾
                }
                // [BUG-FIX 7] 一次性任务执行完（以及执行期间被取消的周期任务）必须清掉反查表。
                // 原来的 else{} 是空分支：每个 runAfter / 被取消的周期任务都会在 timer_index_
                // 里残留一条，越跑越大，而且 cancelTask 会对已执行完的任务错误返回 true。
                timer_index_.erase(tcb.id_);
                continue;
            }
            //没事睡觉
            cv_.wait(lock,[this]{
                return !running_.load(std::memory_order_acquire) ||
                !ready_event_.empty() || !timer_task_.empty();
            });
        }
    }catch(...){
        // 内部致命错误：交给用户注册的异常处理器，并把自己标记为已停止。
        // worker_thread_ 仍保持可 join，外部 stop()/析构会正常 join 收尾。
        running_.store(false, std::memory_order_release);
        ExceptionHandler h;
        { std::lock_guard<std::mutex> lk(mutex_); h = exception_handler_; }
        if(h){ try{ h(std::current_exception()); }catch(...){} }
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