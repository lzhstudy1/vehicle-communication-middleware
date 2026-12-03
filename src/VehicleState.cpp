#include "vcm/VehicleState.hpp"

#include <algorithm>

void VehicleState::update(const std::string& name, double value,
                          std::chrono::steady_clock::time_point when) {
    std::unique_lock<std::mutex> lock(mtx_);
    // operator[] 会默认构造 SignalValue；count 从 0 递增到 1，表示"第一次有效值"
    SignalValue& slot = values_[name];
    slot.value = value;
    slot.stamp = when;
    ++slot.count;
}

std::optional<SignalValue> VehicleState::get(const std::string& name) const {
    std::lock_guard<std::mutex> lock(mtx_);
    auto it = values_.find(name);
    if (it == values_.end()) return std::nullopt;
    return it->second;   // 拷一份返回，调用方拿到后无需持锁
}

bool VehicleState::has(const std::string& name) const {
    std::lock_guard<std::mutex> lock(mtx_);
    return values_.find(name) != values_.end();
}

std::vector<std::string> VehicleState::names() const {
    std::lock_guard<std::mutex> lock(mtx_);
    std::vector<std::string> out;
    out.reserve(values_.size());
    for (const auto& kv : values_) out.push_back(kv.first);
    std::sort(out.begin(), out.end());
    return out;
}

size_t VehicleState::size() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return values_.size();
}

void VehicleState::clear() {
    std::lock_guard<std::mutex> lock(mtx_);
    values_.clear();
}
