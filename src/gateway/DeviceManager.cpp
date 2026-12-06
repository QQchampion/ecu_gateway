#include "gateway/DeviceManager.h"

using namespace std::chrono_literals;

// 登记设备
DeviceStateChange DeviceManager::on_registered(message::DeviceId id, TimePoint now)
{
    const auto previous = state(id);
    // insert_or_assign：根据key去更新value,若不存在，直接插入
    devices_.insert_or_assign(id, DeviceInfo{DeviceState::ONLINE, now, 0, TimePoint{}});
    active_devices_.insert(id);
    return {id, previous, DeviceState::ONLINE};
}

// 处理设备心跳是否存活 / 掉线后确认连接
std::optional<DeviceStateChange> DeviceManager::on_heartbeat(message::DeviceId id, TimePoint now)
{
    if (!is_active(id)) return std::nullopt;
    auto& device = devices_.at(id); // at()，根据key查询value
    // 更新最后一次心跳时间
    device.last_heartbeat = now;
    if (device.state == DeviceState::ONLINE) return std::nullopt;
    // 尚未记录第一次恢复心跳，或者两次恢复心跳间隔超过3秒，重新开始计数
    if (device.recovery_count == 0 || now - device.last_recovery_heartbeat > 3s) { // 之前没恢复过且两次超时
        device.recovery_count = 1;
        device.last_recovery_heartbeat = now;
        return std::nullopt;
    }
    // 第二次恢复心跳在3秒内到达，恢复设备ONLINE状态
    const auto previous = device.state;
    device.state = DeviceState::ONLINE;
    device.recovery_count = 0;
    device.last_recovery_heartbeat = TimePoint{};
    return DeviceStateChange{id, previous, DeviceState::ONLINE};
}

// 处理设备断开连接
std::optional<DeviceStateChange> DeviceManager::on_disconnected(message::DeviceId id)
{
    // 检查设备活跃情况
    if (active_devices_.erase(id) == 0) return std::nullopt;
    // erase：从集合中删除指定的元素，并返回实际删除的元素数量；1成功删除，0失败删除
    
    // 设备设置为状态等信息
    auto& device = devices_.at(id);
    const auto previous = device.state;
    device.state = DeviceState::OFFLINE;
    device.recovery_count = 0;
    device.last_recovery_heartbeat = TimePoint{}; // 时间置为默认初始时间
    if (previous == DeviceState::OFFLINE) return std::nullopt;
    // 更新设备状态变化记录
    return DeviceStateChange{id, previous, DeviceState::OFFLINE};
}

// 检查所有设备是否发生心跳超时
std::vector<DeviceStateChange> DeviceManager::check_timeouts(TimePoint now)
{
    std::vector<DeviceStateChange> changes;
    // 遍历所有活跃设备
    for (const auto id : active_devices_) {
        auto& device = devices_.at(id);
        const auto elapsed = now - device.last_heartbeat;
        const auto next = elapsed >= 6s ? DeviceState::OFFLINE
                        : elapsed >= 3s ? DeviceState::DEGRADED : device.state;
        // 设备状态发生变化，要么离线，要么异常
        if (next != device.state &&
            !(device.state == DeviceState::OFFLINE && next == DeviceState::DEGRADED)) {
            const auto previous = device.state;
            device.state = next;
            changes.push_back({id, previous, next});
        }
    }
    // 返回值为，状态发生变化的设备及其先前与现在状态
    return changes;
}

// 查询指定设备当前的状态
std::optional<DeviceState> DeviceManager::state(message::DeviceId id) const
{
    const auto it = devices_.find(id);
    // 没查到则返回空，否则返回状态
    return it == devices_.end() ? std::nullopt : std::optional<DeviceState>(it->second.state);
}

// 查询指定设备的完整信息
std::optional<DeviceInfo> DeviceManager::info(message::DeviceId id) const
{
    const auto it = devices_.find(id);
    return it == devices_.end() ? std::nullopt : std::optional<DeviceInfo>(it->second);
}

// 判断设备是否活跃
bool DeviceManager::is_active(message::DeviceId id) const
{
    return active_devices_.find(id) != active_devices_.end(); // 找到返回1
}
