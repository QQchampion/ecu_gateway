/* 该文件作用：通过临时日志验证文件跟读、半行处理、设备状态和拆包、错序与本地控制超时。 */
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
static bool testControls(Monitor& window,QTemporaryFile& log){
    using namespace message;
    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost,5000)) return false;
    auto buttons=window.findChildren<QPushButton*>();
    auto findButton=[&buttons](const QString& name){
        for (auto button: buttons)
            if (button->text()==name) return button;
        return static_cast<QPushButton*>(nullptr);
    };
    pumpEvents(200);
    log.write("Registered: External Client\nRegistered: Power ECU\nHeart");
    log.flush();
    pumpEvents(300);
    log.write("beat: Power ECU\nUART received: src=BCM ECU dst=Gateway type=4 seq=8\nState: BCM ECU NONE -> ONLINE\n");
    log.flush();
    pumpEvents(300);
    for(auto view:window.findChildren<QTableView*>()){
        if(view->model()->columnCount()==4 && view->model()->index(1,1).data()!="ONLINE") return false;
        if(view->model()->columnCount()==7 && view->model()->rowCount()!=5) return false;
    }
    findButton("清空显示")->click();
    auto peer=server.nextPendingConnection();
    if (!peer) return false;
    TcpFrameDecoder decoder;
    std::vector<Message> received;
    bool valid=true;
    bool silent=false;
    QObject::connect(peer,&QTcpSocket::readyRead,&server,[&]{
        const auto bytes=peer->readAll();
        auto frames=decoder.feed(reinterpret_cast<const std::uint8_t*>(bytes.constData()),bytes.size());
        if (!frames) { valid=false; return; }
        for (const auto& frame: *frames) {
            auto message=deserialize_message(frame);
            if (!message) { valid=false; return; }
            received.push_back(*message);
            if (message->msg_type!=MessageType::CONTROL_REQ) continue;
            if(silent) continue;
            // 先返回错误序号的成功帧，再把正确响应拆成两段。
            auto wrong=*encode_tcp_frame(*serialize_message({DeviceId::BCM_ECU,DeviceId::EXTERNAL_CLIENT,
                MessageType::CONTROL_RESP,message->seq+10,ControlRespPayload{ControlResult::SUCCESS,ErrorCode::SUCCESS,""}}));
            const auto json=serialize_message({DeviceId::BCM_ECU,DeviceId::EXTERNAL_CLIENT,
                                              MessageType::CONTROL_RESP,message->seq,
                                              ControlRespPayload{ControlResult::SUCCESS,ErrorCode::SUCCESS,""}});
            const auto reply=encode_tcp_frame(*json);
            QByteArray bytes(reinterpret_cast<const char*>(reply->data()),reply->size());
            peer->write(QByteArray(reinterpret_cast<const char*>(wrong.data()),wrong.size())+bytes.left(3));
            QTimer::singleShot(50,peer,[peer,bytes]{peer->write(bytes.mid(3));});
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
            pumpEvents(25);
            if(button->isEnabled()) return false;
            pumpEvents(100);
            auto last=std::find_if(received.rbegin(),received.rend(),[](const auto& m){
                return m.msg_type==MessageType::CONTROL_REQ;
            });
            if(!valid || !button->isEnabled() || last==received.rend()) return false;
            const auto& request=std::get<ControlReqPayload>(last->payload);
            if (request.light!=lights[index++] || request.state!=(on?LightState::ON:LightState::OFF))
                return false;
        }
        if (index!=lights.size()) return false;
    }
    // 替换同名文件后跳过历史行，重新观察 TCP 登记、两次心跳及明确断开。
    auto path=log.fileName();
    if(!log.rename(path+".old")) return false;
    QFile fresh(path);
    if(!fresh.open(QIODevice::WriteOnly)) return false;
    fresh.write("Registered: Cluster ECU\n");
    fresh.flush();
    pumpEvents(350);
    if(findButton("开启")->isEnabled()) return false;
    fresh.write("Heartbeat: External Client\nHeartbeat: Cluster ECU\nHeartbeat: Cluster ECU\n"
                "Disconnected: Cluster ECU\nUART received: src=BCM ECU dst=Gateway type=4 seq=12\n"
                "UART received: src=BCM ECU dst=Gateway type=4 seq=13\n");
    fresh.flush();
    pumpEvents(350);
    for(auto view:window.findChildren<QTableView*>())
        if(view->model()->columnCount()==4 && view->model()->index(3,1).data()!="OFFLINE") return false;
    if(!findButton("开启")->isEnabled()) return false;
    fresh.remove();
    silent=true;
    findButton("开启")->click();
    pumpEvents(4500);
    if(findButton("开启")->isEnabled()) return false;
    for (auto output: window.findChildren<QPlainTextEdit*>())
        if (output->toPlainText().contains("超时") && output->toPlainText().contains("BCM · 成功 · 错误码 0")) return true;
    return false;
}

// 检查只读页面交互（输入：Qt 命令行参数；输出：全部验证成功时为零）
int main(int argc,char** argv){
    QApplication app(argc,argv);
    QTemporaryDir dir;
    QTemporaryFile log(dir.filePath("sessionXXXXXX"));
    if(!log.open()) return 1;
    log.write("Registered: Power ECU\n");log.flush();
    Monitor window;
    window.openLog(log.fileName());
    for(auto view:window.findChildren<QTableView*>()){
        if(view->model()->columnCount()==4 && view->model()->index(1,1).data()!="未知") return 2;
        if(view->model()->columnCount()==7 && view->model()->rowCount()!=0) return 3;
    }
    if(!testControls(window,log)) return 8;
    return 0;
}
