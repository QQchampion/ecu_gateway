/* 该文件作用：声明两个独立 ECU 客户端共用的异步连接和状态控件。 */
#pragma once
#include <QtWidgets>
#include <QTcpSocket>
#include "protocol/TcpFrameDecoder.h"
#include "message/MessageTypes.h"

// 双圆仪表只绘制最近成功解码的数据。
class Dashboard : public QWidget {
public:
    std::optional<message::StatusPayload> sample; // 最近接收的车况
    bool stale=true; // 数据过期时降低亮度
protected:
    void paintEvent(QPaintEvent*) override;
};

// 一个进程固定一个 ECU 身份，所有网络调用由 Qt 事件循环异步驱动。
class Ecu : public QWidget {
public:
    explicit Ecu(bool power);
    void toggleConnection();
    void report();
    Dashboard* dashboard=nullptr; // 仅仪表客户端创建
    QCheckBox* pause; // 暂停周期心跳
    QCheckBox* automatic=nullptr; // 动力端周期上报开关
    QTcpSocket socket; // 当前业务连接
    quint64 received=0; // 成功解码的状态数
private:
    void connectPeer();
    void send(message::MessageType type);
    void readFrames();
    void record(const QString& text);
    void makePower(QVBoxLayout* layout);
    bool power_; // true 对应设备 1，false 对应设备 3
    bool wanted_=false; // 手动断开后取消重连
    uint32_t seq_=0; // 主动消息共用的非零序号
    TcpFrameDecoder decoder_; // 按连接缓存未完成 TCP 帧
    QTimer retry_; // 断线重连定时器
    QTimer ticks_; // 心跳与状态调度
    QElapsedTimer age_; // 上次有效状态到达后的时长
    QLabel* link_; // TCP 连接提示
    QPushButton* connect_; // 手动连接或断开
    QPlainTextEdit* history_; // 仅保留最近 200 条记录
    QDoubleSpinBox* speed_; // 车速
    QDoubleSpinBox* rpm_; // 发动机转速
    QDoubleSpinBox* temp_; // 冷却液温度
    QComboBox* engine_; // 发动机状态
};
