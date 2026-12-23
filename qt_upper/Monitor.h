/* 该文件作用：声明独立监控台，数据来自日志文件或本地演示。 */
#pragma once
#include <QtWidgets>
#include "LogEvent.h"
#include <QTcpSocket>
#include <array>
#include "message/MessageTypes.h"
#include "protocol/TcpFrameDecoder.h"

// 窗口管理显示缓存、只读日志跟读和本地协议表单。
class Monitor : public QMainWindow {
public:
    Monitor();
    void openLog(const QString& path);
private:
    void switchSource(bool demo);
    void readLog();
    void ingest(const QString& line);
    void resetDevices();
    void filter();
    QWidget* devicesPage();
    QWidget* trafficPage();
    QWidget* formPage(bool debug);
    QWidget* controlPage();
    void updateControlButtons();
    bool sendControlMessage(const message::Message& message);
    void requestLight(std::size_t light, bool on);
    void readControlResponses();
    QTcpSocket controlSocket_; // 外部客户端 TCP 连接
    TcpFrameDecoder controlDecoder_; // 增量解析 TCP 响应
    QTimer replyTimer_; // 本地等待上限，覆盖网关超时和 TCP 传输
    QPushButton* connectControl_{}; // 手动连接或断开真实控制
    std::array<QPushButton*, 6> lightButtons_{}; // 三个灯各有开和关按钮
    std::array<QLabel*, 3> lightStates_{}; // 每个灯最近确认的状态
    quint32 pendingSeq_{}; // 当前等待的序列号，零表示空闲
    std::size_t pendingLight_{}; // 当前请求对应的灯
    bool pendingOn_{}; // 当前请求的目标状态
    QLabel* sourceLabel_; // 当前数据来源或读文件错误
    QList<QLabel*> cards_; // 与设备表同序的状态卡片
    QLabel* notice_; // 最近观测到的状态变化
    QLabel* controlHint_; // 当前控制模式
    QPushButton* simulate_; // 只在演示模式可用
    QPlainTextEdit* controlOutput_; // 灯光请求和模拟回执
    QStandardItemModel devices_; // 固定四行设备
    QStandardItemModel traffic_; // 最近 2000 条日志
    QTableView* trafficView_; // 支持组合过滤的通信列表
    QComboBox *deviceFilter_,*typeFilter_,*channelFilter_; // 三个筛选条件
    QPlainTextEdit* detail_; // 选中行的完整原始日志
    QFile file_; // 只读普通文件
    QByteArray partial_; // 跨读取批次的半行
    bool skipping_{}; // 超长行丢弃至换行
    bool demo_{}; // 演示数据与真实日志互斥
    quint32 seq_{}; // 本地预览的非零序号
    int demoStep_{}; // 演示日志播放位置
};
