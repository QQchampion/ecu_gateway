/* 该文件作用：用真实 Gateway、Qt 窗口和 PTY 验证设备状态、灯控回执与页面缩放。 */
#include "../Monitor.h"
#include "../Theme.h"
#include "../Ecu.h"
#include "protocol/UartFrameCodec.h"
#include <fcntl.h>
#include <pty.h>
#include <unistd.h>
#include <QtEndian>
#include <QTcpServer>

using namespace message;

// 等待异步条件（输入：判定函数、超时毫秒；输出：是否满足条件）
static bool waitFor(std::function<bool()> ready,int limit=5000){
    QElapsedTimer elapsed;
    elapsed.start();
    while(!ready() && elapsed.elapsed()<limit){
        QCoreApplication::processEvents();
        QThread::msleep(10);
    }
    return ready();
}

// 遍历真实窗口布局（输入：窗口、截图目录；输出：尺寸和缩放检查是否通过）
static bool layouts(Monitor& window,QDir shots){
    auto nav=window.findChild<QListWidget*>();
    auto zoom=window.findChild<QComboBox*>("zoom");
    const QStringList names={"devices","network","traffic","protocol","control"};
    for(auto b:window.findChildren<QPushButton*>())
        if(b->text()=="生成业务报文") b->click();
    for(auto size:{QSize(800,600),QSize(1024,768),QSize(1280,720),QSize(1920,1080),QSize()}){
        if(size.isValid()) window.resize(size);
        else window.showMaximized();
        for(int z=0;z<zoom->count();++z){
            zoom->setCurrentIndex(z);
            for(int page=0;page<nav->count();++page){
                nav->setCurrentRow(page);
                QCoreApplication::processEvents();
                QCoreApplication::processEvents();
                if(size.isValid()?window.size()!=size:!window.isMaximized()){
                    qWarning()<<size<<window.size()<<z<<page;
                    return false;
                }
                for(auto b:window.findChildren<QPushButton*>()){
                    if(b->isVisible() && b->width()<b->fontMetrics().horizontalAdvance(b->text())){
                        qWarning()<<b->text()<<size<<z;
                        return false;
                    }
                }
                if((size.width()==1280 && z==2) || (size.width()==800 && z==5)){
                    auto file=names.at(page)+(z==2?".png":"-small.png");
                    if(!window.grab().save(shots.filePath(file))) return false;
                }
            }
        }
    }
    // 从最大档来回调整后复位，验证快捷键和滚轮没有累积误差。
    const int expected[]={2,3,4,3,2,1,2};
    int step=0;
    for(auto key:{Qt::Key_0,Qt::Key_Plus,Qt::Key_Plus,Qt::Key_Minus,Qt::Key_Minus,Qt::Key_Minus,Qt::Key_0}){
        QKeyEvent press(QEvent::KeyPress,key,Qt::ControlModifier);
        QApplication::sendEvent(&window,&press);
        if(zoom->currentIndex()!=expected[step++]) return false;
    }
    if(zoom->currentText()!="100%") return false;
    QWheelEvent wheel({}, {}, {}, QPoint(0,120),Qt::NoButton,Qt::ControlModifier,Qt::NoScrollPhase,false);
    QApplication::sendEvent(&window,&wheel);
    return zoom->currentText()=="110%";
}

// 执行跨进程回归（输入：网关路径、可选截图目录；输出：失败步骤编号或零）
int main(int argc,char** argv){
    QApplication app(argc,argv);
    applyTheme(app);
    QTemporaryDir tmp;
    if(argc<2 || !tmp.isValid()) return 1;
    QTcpServer probe;
    if(!probe.listen(QHostAddress::LocalHost,5000)) return 2;
    probe.close();
    int master,slave;
    if(openpty(&master,&slave,nullptr,nullptr,nullptr)!=0) return 3;
    fcntl(master,F_SETFL,O_NONBLOCK);
    auto path=tmp.filePath("gateway.log");
    QProcess gateway;
    auto env=QProcessEnvironment::systemEnvironment();
    env.insert("GATEWAY_UART_DEVICE",ttyname(slave));
    gateway.setProcessEnvironment(env);
    gateway.setProcessChannelMode(QProcess::MergedChannels);
    gateway.setStandardOutputFile(path);
    auto start=[&]{
        gateway.start(argv[1],{});
        return waitFor([&]{
            QFile log(path);
            return gateway.state()==QProcess::Running && log.open(QIODevice::ReadOnly) &&
                   log.readAll().contains("Gateway listening");
        });
    };
    if(!start()) return 4;
    Monitor window;
    window.openLog(path);
    window.show();
    Ecu power(true),cluster(false);
    QAbstractItemModel* devices=nullptr;
    for(auto view:window.findChildren<QTableView*>())
        if(view->model()->columnCount()==4) devices=view->model();
    auto state=[&](int r){return devices->index(r,1).data().toString();};
    QList<QPushButton*> buttons;
    for(auto b:window.findChildren<QPushButton*>())
        if(b->text()=="关闭" || b->text()=="开启") buttons.append(b);
    if(!devices || buttons.size()!=6) return 5;
    auto send=[&](Message msg){
        auto frame=encode_uart_frame(msg);
        return frame && write(master,frame->data(),frame->size())==ssize_t(frame->size());
    };
    quint32 seq=0;
    QTimer beats;
    QObject::connect(&beats,&QTimer::timeout,[&]{
        send({DeviceId::BCM_ECU,DeviceId::GATEWAY,MessageType::HEARTBEAT,++seq,HeartbeatPayload{}});
    });
    beats.start(750);
    if(!waitFor([&]{return state(0)=="ONLINE";})) return 6;
    power.toggleConnection();
    cluster.toggleConnection();
    if(!waitFor([&]{return state(1)=="ONLINE" && state(3)=="ONLINE" && buttons.first()->isEnabled();})) return 7;
    window.findChild<QListWidget*>()->setCurrentRow(4);
    // 以串口实际字节核对灯型、状态和序号，再从 PTY 送回独立结果。
    auto exercise=[&](int i,bool fail=false,bool timeout=false){
        auto label=window.findChild<QLabel*>(QString("light%1").arg(i/2));
        buttons[i]->click();
        buttons[(i+1)%6]->click();
        if(!label || label->text()!="处理中" || buttons.first()->isEnabled()) return false;
        QByteArray bytes;
        if(!waitFor([&]{
            char data[64];
            auto n=read(master,data,sizeof(data));
            if(n>0) bytes.append(data,n);
            return bytes.size()>=16;
        })) return false;
        auto wire=qFromBigEndian<quint32>(bytes.constData()+7);
        auto expected=encode_uart_frame({DeviceId::EXTERNAL_CLIENT,DeviceId::BCM_ECU,MessageType::CONTROL_REQ,wire,
            ControlReqPayload{ControlCommand::SET_LIGHT,static_cast<LightType>(i/2),i%2?LightState::ON:LightState::OFF}});
        if(!expected || bytes!=QByteArray(reinterpret_cast<const char*>(expected->data()),expected->size())) return false;
        if(!timeout && !send({DeviceId::BCM_ECU,DeviceId::EXTERNAL_CLIENT,MessageType::CONTROL_RESP,wire,
            ControlRespPayload{fail?ControlResult::FAILED:ControlResult::SUCCESS,
                               fail?ErrorCode::UNSUPPORTED_LIGHT:ErrorCode::SUCCESS,""}})) return false;
        if(!waitFor([&]{return buttons.first()->isEnabled();})) return false;
        if(!fail && !timeout) return label->text()==(i%2?"开":"关");
        for(auto edit:window.findChildren<QPlainTextEdit*>())
            if(edit->toPlainText().contains(timeout?"BCM_TIMEOUT":"1003")) return label->text()=="未知";
        return false;
    };
    for(int i:{1,0,3,2,5,4}) if(!exercise(i)) return 10+i;
    if(!exercise(0,true) || !exercise(1,false,true) || !exercise(1)) return 17;
    if(argc==3){
        QDir shots(argv[2]);
        if(!shots.mkpath(".") || !layouts(window,shots)) return 18;
    }
    // 重开原日志路径后仅观察新行，历史登记不能恢复设备。
    window.openLog(path);
    if(state(2)!="未知" || !waitFor([&]{return state(1)=="ONLINE" && state(3)=="ONLINE" && buttons.first()->isEnabled();})) return 24;
    power.toggleConnection();
    cluster.toggleConnection();
    if(!waitFor([&]{return state(1)=="OFFLINE" && state(3)=="OFFLINE";})) return 19;
    beats.stop();
    if(!waitFor([&]{return state(2)=="DEGRADED" && !buttons.first()->isEnabled();}) ||
       !waitFor([&]{return state(2)=="OFFLINE";})) return 20;
    beats.start();
    if(!waitFor([&]{return buttons.first()->isEnabled();})) return 21;
    buttons.first()->click();
    gateway.kill();
    gateway.waitForFinished();
    if(!waitFor([&]{return state(0)=="未连接" && state(2)=="未知" && !buttons.first()->isEnabled();})) return 22;
    tcflush(slave,TCIOFLUSH);
    if(!start() || !waitFor([&]{return buttons.first()->isEnabled();},8000) || !exercise(5)) return 23;
    gateway.terminate();
    gateway.waitForFinished();
    close(master);
    close(slave);
    qInfo()<<"PASS: TCP/PTY, six commands, error, timeout, disconnect, recovery and restart";
}
