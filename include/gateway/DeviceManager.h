/* 该文件作用：维护已登记设备的心跳和在线状态，供 TCP 与 UART 接入共用。 */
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
    message::DeviceId id; // 发生状态变化的设备
    std::optional<DeviceState> old_state; // 首次登记时没有旧状态
    DeviceState new_state; // 变更后的状态
};

// 根据心跳更新设备状态，连接句柄由接入层管理。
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
    // 接入身份仍有效、需要继续检查心跳的设备 ID，包含 TCP 和 UART
    std::unordered_set<message::DeviceId> active_devices_;
};
