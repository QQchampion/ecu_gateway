#include "gateway/DeviceManager.h"

#include <cassert>
#include <chrono>

int main()
{
    using message::DeviceId;
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    const Clock::time_point start{};
    DeviceManager manager;
    assert(!manager.state(DeviceId::POWER_ECU));
    assert(!manager.on_heartbeat(DeviceId::POWER_ECU, start));
    assert(!manager.info(DeviceId::POWER_ECU));

    const auto first = manager.on_registered(DeviceId::POWER_ECU, start);
    assert(!first.old_state && first.new_state == DeviceState::ONLINE);
    assert(manager.is_active(DeviceId::POWER_ECU));
    assert(manager.info(DeviceId::POWER_ECU)->last_heartbeat == start);
    assert(!manager.on_heartbeat(DeviceId::POWER_ECU, start + 1s));
    assert(manager.info(DeviceId::POWER_ECU)->last_heartbeat == start + 1s);
    assert(manager.check_timeouts(start + 3999ms).empty());
    auto changes = manager.check_timeouts(start + 4s);
    assert(changes.size() == 1 && changes[0].old_state == DeviceState::ONLINE &&
           changes[0].new_state == DeviceState::DEGRADED);
    assert(manager.check_timeouts(start + 4s).empty());

    assert(!manager.on_heartbeat(DeviceId::POWER_ECU, start + 5s));
    assert(manager.state(DeviceId::POWER_ECU) == DeviceState::DEGRADED);
    assert(manager.info(DeviceId::POWER_ECU)->recovery_count == 1);
    auto recovered = manager.on_heartbeat(DeviceId::POWER_ECU, start + 8s);
    assert(recovered && recovered->old_state == DeviceState::DEGRADED &&
           recovered->new_state == DeviceState::ONLINE);
    assert(manager.info(DeviceId::POWER_ECU)->recovery_count == 0);

    changes = manager.check_timeouts(start + 14s);
    assert(changes.size() == 1 && changes[0].old_state == DeviceState::ONLINE &&
           changes[0].new_state == DeviceState::OFFLINE);
    assert(manager.is_active(DeviceId::POWER_ECU));
    assert(!manager.on_heartbeat(DeviceId::POWER_ECU, start + 15s));
    assert(manager.state(DeviceId::POWER_ECU) == DeviceState::OFFLINE);
    assert(manager.info(DeviceId::POWER_ECU)->recovery_count == 1);
    assert(!manager.on_heartbeat(DeviceId::POWER_ECU, start + 18s + 1ms));
    assert(manager.info(DeviceId::POWER_ECU)->recovery_count == 1);
    assert(manager.state(DeviceId::POWER_ECU) == DeviceState::OFFLINE);
    recovered = manager.on_heartbeat(DeviceId::POWER_ECU, start + 21s + 1ms);
    assert(recovered && recovered->old_state == DeviceState::OFFLINE &&
           recovered->new_state == DeviceState::ONLINE);

    const auto disconnected = manager.on_disconnected(DeviceId::POWER_ECU);
    assert(disconnected && disconnected->new_state == DeviceState::OFFLINE);
    assert(!manager.is_active(DeviceId::POWER_ECU));
    assert(!manager.on_heartbeat(DeviceId::POWER_ECU, start + 22s));
    assert(manager.info(DeviceId::POWER_ECU)->last_heartbeat == start + 21s + 1ms);
    assert(manager.check_timeouts(start + 100s).empty());
    const auto registered_again = manager.on_registered(DeviceId::POWER_ECU, start + 101s);
    assert(registered_again.old_state == DeviceState::OFFLINE &&
           registered_again.new_state == DeviceState::ONLINE);
    assert(manager.is_active(DeviceId::POWER_ECU));
    assert(manager.info(DeviceId::POWER_ECU)->last_heartbeat == start + 101s);
    assert(manager.info(DeviceId::POWER_ECU)->recovery_count == 0);

    manager.on_registered(DeviceId::CLUSTER_ECU, start);
    changes = manager.check_timeouts(start + 3s);
    assert(changes.size() == 1 && changes[0].id == DeviceId::CLUSTER_ECU &&
           changes[0].new_state == DeviceState::DEGRADED);
    changes = manager.check_timeouts(start + 6s);
    assert(changes.size() == 1 && changes[0].new_state == DeviceState::OFFLINE);
    assert(manager.is_active(DeviceId::CLUSTER_ECU));
    assert(manager.state(DeviceId::CLUSTER_ECU) == DeviceState::OFFLINE);
}
