#include"vcm/Task_Scheduler.hpp"
#include<gtest/gtest.h>
#include<atomic>
#include<chrono>
#include<thread>
#include<stdexcept>

class TaskSchedulerTest : public :: testing::Test{
protected:
    TaskScheduler s;
};

using namespace std::chrono_literals;
using Clock = TaskScheduler::Clock;

namespace{
    template<typename Pred>
    bool waitUntil(Pred pred,std::chrono::milliseconds timeout = 2000ms){
        const auto deadline = Clock::now() + timeout;
        while(Clock::now() < deadline){
            if(pred()) return true;
            std::this_thread::sleep_for(2ms);
        }
        return false;
    }
}

//-----1.空闲时急速响应---
TEST_F(TaskSchedulerTest, SubmitRunsImmediatelyWhenIdle){
    s.start();
    std::atomic<bool > ran{false};
    auto t0 = Clock::now();
    s.submit([&]{
        ran = true;
    });
    ASSERT_TRUE(waitUntil([&]{ return ran.load(); },500ms));
    EXPECT_LT(Clock::now() - t0, 100ms);
    s.stop();
}

//-----2.启动前提交任务不会丢失---
TEST_F(TaskSchedulerTest,SubmitBeforeStartIsNotLost){
    std::atomic <int> count{1};
    s.submit([&]{
        count.fetch_add(1);
    });
    s.submit([&]{
        count.fetch_add(1);
    });
    auto t0 = Clock::now();
    s.start();
    ASSERT_TRUE(waitUntil([&]{ return count.load() == 3; },500ms));
    EXPECT_LT(Clock::now() - t0, 200ms);
    s.stop();
}

//----3.测试是否有任务夹紧
TEST_F(TaskSchedulerTest,SlowHandlerDoesNotFlood){
    std::atomic<int> count{0};
    std::atomic<bool> done{true};
    s.start();
    s.runEvery([&]{
        count.fetch_add(1);
        if(done.exchange(false)){
             std::this_thread::sleep_for(400ms);//执行次数预计小于1+300/30 = 11次
        }
    },30);
    std::this_thread::sleep_for(700ms);//主线程睡眠等待任务执行
    //第一个任务睡眠400ms,
    
    s.stop();
    EXPECT_LE(count.load(), 12);
    EXPECT_GE(count.load(), 2);

}
// ----4.stop后不会运行并且连续stop不会崩溃s
TEST_F(TaskSchedulerTest,StopJoinsCleanly){
    s.start();
    std::atomic<int> count{0};
    s.runEvery([&]{
        count.fetch_add(1);
    },30);
    ASSERT_TRUE(waitUntil([&]{ return count.load() >= 2; },500ms));
    s.stop();
    EXPECT_FALSE(s.isRunning());
    const int frozen = count.load();
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(count.load(), frozen);
    s.stop();
}

//-----5.重启后时间对齐----
TEST_F(TaskSchedulerTest,RestartRebaseTime){
    std::atomic<int> count{0};
    s.start();
    s.runEvery([&]{
        count.fetch_add(1);
    },50);
    ASSERT_TRUE(waitUntil([&] {return count.load() >= 2;},500ms));
    s.stop();
    const int before = count.load();
    s.start();
    std::this_thread::sleep_for(120ms);
    const int after = count.load() - before;
    EXPECT_LE(after,4); //若对齐则必定小于4
    s.stop();
}

//----6.删除任务----
 TEST_F(TaskSchedulerTest, CancelTaskWorksForTimerAndEvent) {
    s.start();
    std::atomic<int> count{1};

    const auto id1 = s.runEvery([&] { count.fetch_add(1); }, 20);
    ASSERT_TRUE(waitUntil([&] { return count.load() >= 2; }, 500ms));

    ASSERT_TRUE(s.cancelTask(id1));
    std::this_thread::sleep_for(60ms);         
    const int base = count.load();
    std::this_thread::sleep_for(120ms);         
    EXPECT_EQ(count.load(), base);
    const auto id2 = s.registerEvent([&] { count.fetch_add(1); });
    ASSERT_TRUE(s.cancelTask(id2));
    EXPECT_FALSE(s.triggerEvent(id2));          
    s.stop();
}

 
//----7.防止饿死机制---
TEST_F(TaskSchedulerTest,EventBacklogDoesNotStarveTimers){
    s.start();
    std::atomic<int> count1{0};
    std::atomic<int> count2{0};
    
    for(int i = 0; i < 30;i++){
        s.submit([&]{
            count1.fetch_add(1);
        });
    }
    s.runEvery([&]{
        count2.fetch_add(1);
    },50);
    std::this_thread::sleep_for(300ms);
    s.stop();
    EXPECT_GE(count2.load(), 3);
}

//----8.炮异常但不能停摆
TEST_F(TaskSchedulerTest, ExceptionInTaskDoesNotKillLoop) {
    std::atomic<int> caught{0};
    std::atomic<int> n{0};

    s.setExceptionHandler([&](std::exception_ptr) { 
        caught.fetch_add(1); 
    });
    s.start();
    s.runEvery([&] {
        int current = n.fetch_add(1); 
        if (current < 3) {
            throw std::runtime_error("Boom! 业务代码崩了");
        }
    }, 20);

    ASSERT_TRUE(waitUntil([&] { 
        return n.load() >= 5; 
    }, 2000ms)) << "调度器被异常炸死了，后续任务未能执行！";
    EXPECT_GE(caught.load(), 3) << "异常处理器没有捕获到指定的异常！";
    s.stop();
}
