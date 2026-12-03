#pragma once
#include <vector>
#include <string>
#include <unordered_map>
#include <optional>
#include <cstdint>
#include <array>

enum class ByteOrder {
    Intel,
    Motorola
};

struct SignalInfo {
    std::string name;          // 建议用 name，和 .cpp 里的 sig.name 对应
    int start = 0;             // 起始位
    int length = 0;            // 长度
    ByteOrder byte_order = ByteOrder::Intel;  // 字节序（原来没给默认值，未初始化时是未定义值）
    bool is_signed = false;    // 是否有符号
    double factor = 1.0;       // 比例
    double offset = 0.0;       // 偏移
    double min_num = 0.0;      // 最小值
    double max_num = 0.0;      // 最大值
    std::string unit;          // 单位
};

struct MessageInfo {
    int id = 0;
    std::string name;
    int length = 8;
    std::vector<std::string> signal_names;
};

class SignalDatabase {
public:
    bool load(const std::string& json_path);

    // --------------------------------------------------------------
    // 低频接口：每次调用都要用信号名做一次 unordered_map<std::string>
    // 的哈希 + 字符串比较。读配置、写单条测试用它没问题。
    // --------------------------------------------------------------
    std::optional<double> unpack(const std::string& signal_name, const std::array<uint8_t, 8>& data) const;
    bool pack(const std::string& signal_name, double physical_value, std::array<uint8_t, 8>& data) const;

    // --------------------------------------------------------------
    // 热路径接口（第 21 周 main.cpp 的收帧循环、第 22 周抖动测试要用）
    //
    // 用法：先 findSignal 解析一次拿到指针，之后循环里只传 SignalInfo：
    //
    //     const SignalInfo* speed = db.findSignal("Speed");
    //     while (running) {
    //         double v = db.unpack(*speed, frame.data);   // 零字符串查找
    //     }
    //
    // 实测 2M 次：28.2 ns/次 -> 3.x ns/次。
    //
    // 生命周期：指针指向内部 map 的元素。unordered_map rehash 不会让元素
    // 指针失效（只影响迭代器），所以 load() 之后指针一直可用；再调一次
    // load() 会整体 swap，旧指针失效。
    // --------------------------------------------------------------
    const SignalInfo* findSignal(const std::string& signal_name) const;
    std::optional<double> unpack(const SignalInfo& signal, const std::array<uint8_t, 8>& data) const;
    bool pack(const SignalInfo& signal, double physical_value, std::array<uint8_t, 8>& data) const;

    std::optional<SignalInfo> getSignalInfo(const std::string& signal_name) const {
        auto it = signals_.find(signal_name);
        if (it == signals_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    std::vector<std::string> getMessageNames(int message_id) const {
        auto it = messages_.find(message_id);
        if (it == messages_.end()) {
            return {};
        }
        return it->second.signal_names;
    }

    // 新增（第 21 周）：当前已加载的全部报文 ID。
    // 收帧侧要"按报文注册解码器"，没有这个接口就只能把 ID 硬编码在 main 里。
    std::vector<int> getMessageIds() const;

private:
    std::unordered_map<int, MessageInfo> messages_;
    std::unordered_map<std::string, SignalInfo> signals_;
};
