#pragma once

#include "message/MessageTypes.h"

#include <chrono>
#include <cstddef>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// 设备状态：在线、异常、离线
enum class DeviceState { ONLINE, DEGRADED, OFFLINE };

// 设备状态数据结构
struct DeviceInfo {
    DeviceState state; // 设备状态
    // 最后一次心跳时间，判断超时
    std::chrono::steady_clock::time_point last_heartbeat;
    std::size_t recovery_count; // 恢复心跳次数
    // 上次心跳恢复时间，判断恢复
    std::chrono::steady_clock::time_point last_recovery_heartbeat;
};

// 设备状态变化记录
struct DeviceStateChange {
    message::DeviceId id;
    std::optional<DeviceState> old_state;
    DeviceState new_state;
};

class DeviceManager {
public:
    // 定义时间类型
    using TimePoint = std::chrono::steady_clock::time_point;

    // 登记设备
    DeviceStateChange on_registered(message::DeviceId id, TimePoint now);
    // 处理设备心跳是否存活 / 掉线后确认连接
    std::optional<DeviceStateChange> on_heartbeat(message::DeviceId id, TimePoint now);
    // 处理设备断开连接
    std::optional<DeviceStateChange> on_disconnected(message::DeviceId id);
    // 检查所有设备是否发生心跳超时
    std::vector<DeviceStateChange> check_timeouts(TimePoint now);
    // 查询指定设备当前的状态
    std::optional<DeviceState> state(message::DeviceId id) const;
    // 查询指定设备的完整信息
    std::optional<DeviceInfo> info(message::DeviceId id) const;
    // 判断设备是否处于活跃设备集合中(active_devices_)
    bool is_active(message::DeviceId id) const;

private:
    // 保存所有设备状态记录
    std::unordered_map<message::DeviceId, DeviceInfo> devices_;
    // 活跃设备列表(保存完成身份注册且TCP仍连接然的设备ID)
    std::unordered_set<message::DeviceId> active_devices_;
};
