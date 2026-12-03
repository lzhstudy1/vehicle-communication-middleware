#include "vcm/signal_database.hpp"
#include "nlohmann/json.hpp"

#include <cmath>      // std::llround / std::isfinite
#include <cstring>    // std::memcpy
#include <fstream>
#include <iostream>
#include <utility>    // std::move

using json = nlohmann::json;

namespace {

inline uint64_t maskOf(int len) {
    return len >= 64 ? ~0ULL : ((uint64_t{1} << len) - 1);
}

// 把 8 字节按小端读成 uint64_t。
// 用 memcpy 而不是 reinterpret_cast<uint64_t*>(p)：
// 后者违反严格别名规则（-Wstrict-aliasing 下是 UB），memcpy 会被编译器
// 优化成一条 mov 指令，零额外开销。
inline uint64_t loadLe64(const uint8_t* p) {
    uint64_t v = 0;
    std::memcpy(&v, p, sizeof v);
    return v;
}

inline int64_t signExtend(uint64_t raw, int len) {
    if (len >= 64) return static_cast<int64_t>(raw);  // 已经是满 64 位，直接转
    const uint64_t m = uint64_t{1} << (len - 1);
    return static_cast<int64_t>((raw ^ m) - m);
}

// 校验信号几何是否落在 8 字节帧内。
// 旧实现完全没有校验，start=56 / length=16 会直接越界读 data[8]
// （std::array::operator[] 不检查边界），是内存越界而不是异常。
bool geometryOk(int start, int len, ByteOrder order) {
    if (len <= 0 || len > 64 || start < 0 || start > 63) return false;

    if (order == ByteOrder::Intel) {
        // Intel：位号从 start 一路递增，不能超过第 64 位
        return start + len <= 64;
    }

    // Motorola：位号从 start 开始递减，bit 0 之后跳到下一字节的 bit 7。
    // 需要确认「最后一位」落在哪个字节。
    const int first_byte = start >> 3;
    const int end_bit    = start & 7;                 // 本字节内还剩 end_bit+1 位
    const int remain     = len - (end_bit + 1);       // 跨到后续字节的位数
    if (remain <= 0) return true;                     // 整个信号都在同一个字节
    const int last_byte = first_byte + (remain + 7) / 8;
    return last_byte <= 7;
}

inline uint64_t extractIntel(int start, int len, const uint8_t* data) {
    uint8_t buf[16] = {};              // 16 字节缓冲：byte 最大 7，读 8 字节到 buf[14]，不越界
    std::memcpy(buf, data, 8);
    const int byte  = start >> 3;      // 等价于 /8，但移位更快、意图更清楚
    const int shift = start & 7;       // 等价于 %8
    const uint64_t win = loadLe64(buf + byte);
    return (win >> shift) & maskOf(len);
}

inline uint64_t extractMotorola(int start, int len, const uint8_t* data) {
    uint8_t buf[16] = {};
    std::memcpy(buf, data, 8);
    const int byte = start >> 3;
    const int r    = start & 7;
    const uint64_t win = __builtin_bswap64(loadLe64(buf + byte));  // 小端读入后整体翻转 = 大端窗口
    const int shift = 57 + r - len;      // geometryOk 已保证这个值 >= 0
    return (win >> shift) & maskOf(len);
}

inline void writeIntel(int start, int len, uint64_t raw, std::array<uint8_t, 8>& data) {
    for (int i = 0; i < len; ++i) {
        const int pos  = start + i;
        const int byte = pos >> 3;
        const uint8_t m = static_cast<uint8_t>(1u << (pos & 7));
        if ((raw >> i) & 1ULL) data[byte] |= m;               // 置 1
        else                   data[byte] &= static_cast<uint8_t>(~m);  // 清 0
    }
}

inline void writeMotorola(int start, int len, uint64_t raw, std::array<uint8_t, 8>& data) {
    int byte = start >> 3;
    int bit  = start & 7;
    for (int i = 0; i < len; ++i) {
        const uint8_t m = static_cast<uint8_t>(1u << bit);
        // raw 的最高位对应序列的第一位（MSB）
        if ((raw >> (len - 1 - i)) & 1ULL) data[byte] |= m;
        else                               data[byte] &= static_cast<uint8_t>(~m);

        // 锯齿推进：先读当前位，再决定是退到 7 还是减 1
        // （旧实现把 current_bit-- 写在 if/else 外面，注释里那版其实是错的）
        if (bit == 0) { bit = 7; ++byte; } else { --bit; }
    }
}

}  // namespace

bool SignalDatabase::load(const std::string& json_path) {
    std::ifstream ifs(json_path);
    if (!ifs.is_open()) {
        std::cerr << "文件打不开: " << json_path << "\n";
        return false;
    }

    json j;
    try {
        ifs >> j;
    } catch (const std::exception& e) {
        std::cerr << "JSON 解析失败: " << e.what() << "\n";
        return false;
    }

    // 局部容器：只有全部解析成功才替换成员，保证强异常安全
    std::unordered_map<int, MessageInfo> msgs;
    std::unordered_map<std::string, SignalInfo> sigs;

    try {
        for (const auto& msg : j.at("messages")) {
            MessageInfo m;
            m.id     = msg.at("id").get<int>();
            m.name   = msg.at("name").get<std::string>();
            m.length = msg.value("length", 8);

            for (const auto& sj : msg.at("signals")) {
                SignalInfo s;
                s.name       = sj.at("name").get<std::string>();
                s.start      = sj.at("start_bit").get<int>();
                s.length     = sj.at("length").get<int>();
                s.byte_order = (sj.value("byte_order", std::string("intel")) == "intel")
                                   ? ByteOrder::Intel
                                   : ByteOrder::Motorola;
                s.is_signed  = sj.value("is_signed", false);
                s.factor     = sj.value("factor", 1.0);
                s.offset     = sj.value("offset", 0.0);
                s.min_num    = sj.value("min", 0.0);
                s.max_num    = sj.value("max", 0.0);
                s.unit       = sj.value("unit", std::string());

                // 越界配置在加载期就拦下来，而不是等到 unpack 时越界读
                if (!geometryOk(s.start, s.length, s.byte_order)) {
                    std::cerr << "信号几何非法: " << m.name << "." << s.name
                              << " (start=" << s.start << ", length=" << s.length
                              << ", order=" << (s.byte_order == ByteOrder::Intel ? "intel" : "motorola")
                              << ")\n";
                    return false;
                }

                // 信号名是全局唯一的 key：两个报文叫同一个名字会互相覆盖。
                // 旧实现是静默覆盖，调试时极难发现。
                const std::string sig_name = s.name;
                if (!sigs.emplace(sig_name, std::move(s)).second) {
                    std::cerr << "重复的信号名: " << sig_name << "\n";
                    return false;
                }
                m.signal_names.push_back(sig_name);
            }

            if (!msgs.emplace(m.id, std::move(m)).second) {
                std::cerr << "重复的报文 ID: 0x" << std::hex << msg.at("id").get<int>()
                          << std::dec << "\n";
                return false;
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "vehicle.json 结构错误: " << e.what() << "\n";
        return false;
    }

    messages_.swap(msgs);
    signals_.swap(sigs);
    return true;
}

std::optional<double> SignalDatabase::unpack(const std::string& signal_name,
                                             const std::array<uint8_t, 8>& data) const {
    const SignalInfo* s = findSignal(signal_name);
    return s ? unpack(*s, data) : std::nullopt;
}

std::optional<double> SignalDatabase::unpack(const SignalInfo& signal,
                                             const std::array<uint8_t, 8>& data) const {
    // 运行时兜底校验：SignalInfo 也可能由调用方自己构造后传进来
    if (!geometryOk(signal.start, signal.length, signal.byte_order)) {
        return std::nullopt;
    }

    const uint64_t raw = (signal.byte_order == ByteOrder::Intel)
                             ? extractIntel(signal.start, signal.length, data.data())
                             : extractMotorola(signal.start, signal.length, data.data());

    const int64_t v = signal.is_signed ? signExtend(raw, signal.length)
                                       : static_cast<int64_t>(raw);

    return static_cast<double>(v) * signal.factor + signal.offset;
}

// 新增（第 21 周）：报文 ID 列表。顺序不保证，调用方只当集合用。
std::vector<int> SignalDatabase::getMessageIds() const {
    std::vector<int> ids;
    ids.reserve(messages_.size());
    for (const auto& kv : messages_) ids.push_back(kv.first);
    return ids;
}

const SignalInfo* SignalDatabase::findSignal(const std::string& signal_name) const {
    const auto it = signals_.find(signal_name);
    return it == signals_.end() ? nullptr : &it->second;
}

bool SignalDatabase::pack(const std::string& signal_name, double physical_value,
                          std::array<uint8_t, 8>& data) const {
    const SignalInfo* s = findSignal(signal_name);
    return s ? pack(*s, physical_value, data) : false;
}

bool SignalDatabase::pack(const SignalInfo& signal, double physical_value,
                          std::array<uint8_t, 8>& data) const {
    if (!geometryOk(signal.start, signal.length, signal.byte_order)) return false;
    if (signal.factor == 0.0) return false;   // 防止除零

    // 用 !(a >= lo && a <= hi) 而不是 (a < lo || a > hi)：
    // 前者在 physical_value 是 NaN 时也会返回 false，后者会放 NaN 过去。
    if (!(physical_value >= signal.min_num && physical_value <= signal.max_num)) return false;

    const double raw_d = (physical_value - signal.offset) / signal.factor;
    if (!std::isfinite(raw_d)) return false;

    const int64_t v = static_cast<int64_t>(std::llround(raw_d));

    // 物理范围合法 != raw 能塞进 length 位（DBC 的 min/max 经常写错）
    if (signal.is_signed) {
        if (signal.length < 64) {
            const int64_t lo = -(int64_t{1} << (signal.length - 1));
            const int64_t hi = (int64_t{1} << (signal.length - 1)) - 1;
            if (v < lo || v > hi) return false;
        }
    } else {
        if (v < 0) return false;
        if (signal.length < 64 && static_cast<uint64_t>(v) > maskOf(signal.length)) return false;
    }

    const uint64_t raw = static_cast<uint64_t>(v);
    if (signal.byte_order == ByteOrder::Intel) {
        writeIntel(signal.start, signal.length, raw, data);
    } else {
        writeMotorola(signal.start, signal.length, raw, data);
    }
    return true;
}
