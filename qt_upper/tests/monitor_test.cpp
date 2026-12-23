/* 该文件作用：通过临时日志验证文件跟读、半行处理、设备状态和真实模式的灯控限制。 */
#include "../Monitor.h"
#include "message/MessageJsonCodec.h"
#include "protocol/TcpFrameCodec.h"
#include <QTcpServer>
#include <QHostAddress>

// 运行短时间事件循环（输入：毫秒数；输出：无返回值，期间处理套接字和界面事件）
static void pumpEvents(int milliseconds){
    QEventLoop loop;
    QTimer::singleShot(milliseconds,&loop,&QEventLoop::quit);
    loop.exec();
}

// 验证真实控制页的 TCP 交互（输入：已打开日志的监控窗口；输出：三路请求和响应显示是否正确）
static bool testControls(Monitor& window){
    using namespace message;
    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost,5000)) return false;
    auto buttons=window.findChildren<QPushButton*>();
    auto findButton=[&buttons](const QString& name){
        for (auto button: buttons)
            if (button->text()==name) return button;
        return static_cast<QPushButton*>(nullptr);
    };
    auto connectButton=findButton("连接 Gateway 控制");
    if (!connectButton) return false;
    connectButton->click();
    pumpEvents(100);
    auto peer=server.nextPendingConnection();
    if (!peer) return false;
    TcpFrameDecoder decoder;
    std::vector<Message> received;
    bool valid=true;
    QObject::connect(peer,&QTcpSocket::readyRead,&server,[&]{
        const auto bytes=peer->readAll();
        auto frames=decoder.feed(reinterpret_cast<const std::uint8_t*>(bytes.constData()),bytes.size());
        if (!frames) { valid=false; return; }
        for (const auto& frame: *frames) {
            auto message=deserialize_message(frame);
            if (!message) { valid=false; return; }
            received.push_back(*message);
            if (message->msg_type!=MessageType::CONTROL_REQ) continue;
            const auto json=serialize_message({DeviceId::BCM_ECU,DeviceId::EXTERNAL_CLIENT,
                                              MessageType::CONTROL_RESP,message->seq,
                                              ControlRespPayload{ControlResult::SUCCESS,ErrorCode::SUCCESS,""}});
            const auto reply=encode_tcp_frame(*json);
            peer->write(reinterpret_cast<const char*>(reply->data()),reply->size());
        }
    });
    // 登记心跳可能在监听回调安装之前已到达。
    if (peer->bytesAvailable()) emit peer->readyRead();
    if (received.empty()) pumpEvents(250);
    if (received.empty() || received.front().msg_type!=MessageType::HEARTBEAT) return false;
    constexpr std::array lights{LightType::LOW_BEAM,LightType::HIGH_BEAM,LightType::POSITION};
    for (const bool on: {true,false}) {
        std::size_t index=0;
        for (auto button: buttons) {
            if (button->text()!=(on?"开启":"关闭")) continue;
            if (index==lights.size() || !button->isEnabled()) return false;
            button->click();
            if (button->isEnabled()) return false;
            pumpEvents(100);
            if (!valid || !button->isEnabled() || received.back().msg_type!=MessageType::CONTROL_REQ) return false;
            const auto& request=std::get<ControlReqPayload>(received.back().payload);
            if (request.light!=lights[index++] || request.state!=(on?LightState::ON:LightState::OFF))
                return false;
        }
        if (index!=lights.size()) return false;
    }
    for (auto output: window.findChildren<QPlainTextEdit*>())
        if (output->toPlainText().contains("BCM · 成功 · 错误码 0")) return true;
    return false;
}

// 检查只读页面交互（输入：Qt 命令行参数；输出：全部验证成功时为零）
int main(int argc,char** argv){
    QApplication app(argc,argv);
    QTemporaryFile log;
    if(!log.open()) return 1;
    log.write("Registered: Power ECU\nHeartbeat: Pow");log.flush();
    Monitor window;
    window.openLog(log.fileName());
    auto views=window.findChildren<QTableView*>();
    QTableView* devices=nullptr;
    QTableView* traffic=nullptr;
    for(auto view:views){
        if(view->model()->columnCount()==4) devices=view;
        if(view->model()->columnCount()==7) traffic=view;
    }
    if(!devices || !traffic || traffic->model()->rowCount()!=1) return 2;
    if(devices->model()->index(1,1).data().toString()!="ONLINE") return 3;
    log.write("er ECU\nUART received: src=BCM ECU dst=Gateway type=4 seq=8\n");log.flush();
    QEventLoop loop;QTimer::singleShot(650,&loop,&QEventLoop::quit);loop.exec();
    if(traffic->model()->rowCount()!=3 || devices->model()->index(2,1).data().toString()!="尚无记录") return 4;
    // BCM 状态使用 Gateway 的状态变更日志，普通心跳只更新时间。
    if (!log.seek(log.size())) return 6;
    log.write("State: BCM ECU NONE -> ONLINE\nState: BCM ECU ONLINE -> OFFLINE\n"
              "State: BCM ECU OFFLINE -> ONLINE\n");
    log.flush();
    QTimer::singleShot(650,&loop,&QEventLoop::quit);
    loop.exec();
    if(devices->model()->index(2,1).data().toString()!="ONLINE") return 7;
    bool disabled=false;
    for(auto button:window.findChildren<QPushButton*>()){
        if(button->text()=="模拟灯光控制") disabled=!button->isEnabled();
        if(button->text()=="清空显示") button->click();
    }
    if(!disabled || traffic->model()->rowCount()!=0 || log.size()==0) return 5;
    if (!testControls(window)) return 8;
    return 0;
}
