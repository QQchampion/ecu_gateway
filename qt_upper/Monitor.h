/* 该文件作用：声明实时监控台，使用日志跟踪状态，通过 TCP 控制 BCM。 */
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
    ~Monitor() override;
private:
    void connectGateway();
    void setState(int row,const QString& state);
    void checkFreshness();
    void applyZoom();
    void reflow();
    void resizeEvent(QResizeEvent* event) override;
    bool eventFilter(QObject* target,QEvent* event) override;
    QListWidget* nav_{}; // 宽屏导航
    QWidget* rail_{}; // 可折叠侧栏
    QComboBox* compact_{}; // 窄屏页面选择
    QComboBox* zoom_{}; // 页面缩放档位
    QGridLayout* cardsGrid_{}; // 设备卡片网格
    QList<QWidget*> groups_; // 按设备顺序保存卡片
    QBoxLayout* filters_{}; // 通信筛选栏
    QLabel* connection_{}; // TCP 与注册状态
    QTimer retry_; // 单次重连定时器
    bool automatic_{true}; // 手动断开时暂停重试
    QElapsedTimer registration_; // 最近观察到本客户端心跳的时刻
    std::array<QElapsedTimer,4> beats_; // 各设备的单调心跳时钟
    QByteArray anchor_; // 文件尾部校验片段，识别原地截断后快速增长
    int percent_{100}; // 相对原始样式的比例
    int columns_{}; // 当前每行卡片数
    void readLog();
    void ingest(const QString& line);
    void resetDevices();
    void filter();
    QWidget* devicesPage();
    QWidget* trafficPage();
    QWidget* formPage();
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
    QPlainTextEdit* changes_; // 当前会话内最近的设备状态变化
    QBoxLayout* preview_{}; // 宽屏时并排显示协议表单与 JSON
    QLabel* controlHint_; // 当前控制模式
    QPlainTextEdit* controlOutput_; // 灯光请求和真实回执
    QStandardItemModel devices_; // 固定四行设备
    QStandardItemModel traffic_; // 最近 2000 条日志
    QTableView* trafficView_; // 支持组合过滤的通信列表
    QComboBox *deviceFilter_,*typeFilter_,*channelFilter_; // 三个筛选条件
    QPlainTextEdit* detail_; // 选中行的完整原始日志
    QFile file_; // 只读普通文件
    QByteArray partial_; // 跨读取批次的半行
    bool skipping_{}; // 超长行丢弃至换行
    quint32 seq_{}; // 心跳、预览和控制共用非零序号
};
