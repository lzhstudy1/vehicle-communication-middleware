#pragma once
#include<atomic>
#include<vector>
#include<cstdint>
#include<unordered_map>
#include"vcm/isotp_sender.hpp"
#include"vcm/IsoTpReceiver.hpp"
#include"vcm/DTC_Manager.hpp"
#include<chrono>
#include<functional>
#include<optional>
#include<future>

// 协议定时器参数：默认值就是 ISO 14229 的规定，生产代码不传即可。
// 测试注入更短的值（如 300ms），避免每个用例都 sleep 6~8 秒。
// 注：放在类外是因为 GCC 不允许"嵌套类的默认成员初始化器"出现在同一类的默认实参里。
struct UdsTiming{
    std::chrono::milliseconds s3_timeout{5000};      // S3_server：会话保活窗口
    std::chrono::milliseconds nrc78_interval{2000};  // P2*：0x78 重复发送间隔
};

class UdsServer {
    public:
        UdsServer(IsoTpSender& sender, IsoTpReceiver& receiver, UdsTiming timing = UdsTiming{});
        ~UdsServer() {shutdown();}
        bool poll(int timeout_ms = 10);

        enum class Session{
            DEFAULT,//只可读
            PROGRAMMING,//可以刷写ECU
            EXTENDED//诊断测试配置
        };
        Session getSession() const { return session;}

        enum class SecurityLevel{
            LEVEL_1 = 1,
            LEVEL_3 = 3
        };
        SecurityLevel getSecurityLevel() const { return current_level;}

        DtcManager& getDtc(){return dtc_manager;};

        void handleRequest(const std::vector<uint8_t>& req);
        void registerReadDID(uint16_t did, std::function<std::vector<uint8_t>()> readFnc);//读函数
        void registerKeyAlgorithm(SecurityLevel level, std::function<uint32_t(uint32_t)> algo);
        int getLockMessage();
        void registerRouting(uint16_t rid, std::function<std::optional<std::vector<uint8_t>>
            (uint8_t sub_fnc, const std::vector<uint8_t>& req_data)> routing_func);
        void registerDIDWrite(uint16_t did, std::function<bool(const std::vector<uint8_t>&)> write_func);//写函数
        void executeAsyncTask(uint16_t sid, std::function<std::vector<uint8_t>()> longTimeTask);

        bool hasPedingAsync()const{return has_peding_.load(std::memory_order_acquire);};

    private:
        IsoTpSender& sender;
        IsoTpReceiver& receiver;

        std::atomic<bool> routing_running = {false};
        DtcManager dtc_manager;   // 内部自带 mutex_，跨线程读安全
        std::atomic<Session> session{Session::DEFAULT};

        // 安全状态：getSecurityLevel()/getLockMessage() 是 public 接口，可能在别的线程被读，
        // 而 poll() 线程会写 —— 所以必须是原子类型。
        // 之所以 .cpp 一行都不用改：atomic<T> 提供隐式 load/store，==、!、++、< 全部照常编译。
        std::atomic<SecurityLevel> current_level{SecurityLevel::LEVEL_1};
        std::atomic<bool> unlock_level1{false};
        std::atomic<bool> unlock_level3{false};
        std::atomic<int> failed_attempts{0};

        uint32_t current_seed = 0; //发给诊断仪的随机种子（只在 poll 线程内读写）
        std::chrono::steady_clock::time_point lockout_time;//锁定状态开始时间点

        // S3 用"绝对截止时刻"而不是"最后活动时刻"：
        // handleRequest 里写 now + s3_timeout，checkS3Timeout 里只做一次比较。
        // 好处：改阈值时不会回溯影响进行中的会话，且判定路径里没有减法。
        std::chrono::steady_clock::time_point s3_deadline{std::chrono::steady_clock::now()};

          //异步长任务状态
        struct PedingAsync{
            std::future<std::vector<uint8_t>> fut;
            uint16_t sid{};
            std::chrono::steady_clock::time_point last_nrc;
        };
        std::optional<PedingAsync> peding_;//获取后台执行的长任务结果
        std::atomic<bool> has_peding_{false};

        // 必须声明在 sender/receiver 之后，保证与构造函数初始化列表的成员顺序一致（-Wreorder）
        UdsTiming timing_;

        std::unordered_map<uint16_t, std::function<std::vector<uint8_t>() >> readFnc;//DID读取函数映射表
        std::unordered_map<SecurityLevel, std::function<uint32_t(uint32_t)>> safeFnc;
        std::unordered_map<uint16_t, std::function<std::optional<std::vector<uint8_t>>
        (uint8_t sub_fnc, const std::vector<uint8_t>& req_data)>> routingFnc;
        std::unordered_map<uint16_t, std::function<bool(const std::vector<uint8_t>&)>> writeFnc;//DID写函数映射表
        std::unordered_map<uint8_t, std::function<void(const std::vector<uint8_t>&)>> server_map;

        bool isLockout();
        uint32_t getRandNum();
        void checkS3Timeout();
        void registerServerMap();
        void pollPedingAsync();
        void shutdown();

        void handle_0x27(const std::vector<uint8_t>& req);//发送安全请求
        void handle_0x10(const std::vector<uint8_t>& req);//会话控制
        void handle_0x3E(const std::vector<uint8_t>& req);//保持连接
        void handle_0x22(const std::vector<uint8_t>& req);//读取操作
        void handle_0x2E(const std::vector<uint8_t>& req);//写操作
        void handle_0x31(const std::vector<uint8_t>& req);//例程控制
        void handle_0x14(const std::vector<uint8_t>& req);//清除DTC
        void handle_0x19(const std::vector<uint8_t>& req);//读取DTC信息
        void sendNRC(uint8_t sid, uint8_t nrc);
};