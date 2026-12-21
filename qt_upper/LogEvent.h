/* 该文件作用：声明从 Gateway 文本日志能够确定的字段。 */
#pragma once
#include <QString>

// 留空的字段表示日志没有提供，显示层不得推断成功响应或设备在线。
struct LogEvent {
    QString channel; // TCP、UART 或 Gateway
    QString source; // 消息源设备
    QString target; // 目标设备
    QString type; // 业务或日志类型
    QString seq; // UART 日志携带的原始序号
    QString result; // 事件含义
    QString state; // 有明确依据的设备状态变化
    bool heartbeat{}; // 已观测到设备心跳
};
LogEvent parseLog(const QString& line);
