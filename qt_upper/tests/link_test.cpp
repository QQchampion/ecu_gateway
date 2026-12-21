/* 该文件作用：以真实 Gateway 验证两端窗口、日志监控、心跳恢复与重连，保存实际界面截图。 */
#include "../Theme.h"
#include "../Monitor.h"
#include "../Ecu.h"
#include <QTcpServer>

// 等待异步事件（输入：目标条件和毫秒上限；输出：条件是否在截止前满足）
static bool waitFor(std::function<bool()> condition,int timeout=4500){
    QElapsedTimer elapsed;
    elapsed.start();
    while(!condition() && elapsed.elapsed()<timeout){
        QCoreApplication::processEvents();
        QThread::msleep(10);
    }
    return condition();
}

// 自动化联调（输入：网关路径与截图目录；输出：失败步骤编号或成功零值）
int main(int argc,char** argv){
    QApplication app(argc,argv);
    applyTheme(app);
    QLabel fontCheck;
    fontCheck.ensurePolished();
    if(argc!=3) return 1;
    // 按实际排版结果检查字体回退，零号字形表示缺字。
    QTextLayout sampleText("车辆监控仪表通信拓扑",fontCheck.font());
    sampleText.beginLayout();
    sampleText.createLine().setLineWidth(600);
    sampleText.endLayout();
    if(sampleText.glyphRuns().isEmpty()) return 1;
    for(const auto& run:sampleText.glyphRuns())
        if(run.glyphIndexes().contains(0)) return 1;
    QTcpServer probe;
    if(!probe.listen(QHostAddress::LocalHost,5000)) return 2;
    probe.close();
    QDir shots(argv[2]);
    if(!shots.mkpath(".")) return 3;
    QProcess gateway;
    auto env=QProcessEnvironment::systemEnvironment();
    env.remove("GATEWAY_UART_DEVICE");
    gateway.setProcessEnvironment(env);
    gateway.setProcessChannelMode(QProcess::MergedChannels);
    QString path=shots.filePath("session.log");
    gateway.setStandardOutputFile(path);
    gateway.start("stdbuf",{"-oL","-eL",argv[1]});
    auto logged=[&](QByteArray marker){
        QFile f(path);
        return f.open(QIODevice::ReadOnly) && f.readAll().contains(marker);
    };
    if(!waitFor([&]{return logged("Gateway listening");})) return 4;
    Monitor monitor;
    monitor.openLog(path);
    Ecu cluster(false),power(true);
    monitor.show();cluster.show();power.show();
    cluster.toggleConnection();
    if(!waitFor([&]{return logged("Registered: Cluster ECU");})) return 5;
    power.toggleConnection();
    if(!waitFor([&]{return logged("Registered: Power ECU");})) return 6;
    power.report();
    if(!waitFor([&]{return cluster.received==1;})) return 7;
    auto sample=cluster.dashboard->sample.value();
    if(sample.speed_kmh!=88 || sample.rpm!=2600 || sample.coolant_temp_c!=86 || sample.engine_status!=message::EngineStatus::RUNNING) return 8;
    power.automatic->setChecked(true);
    if(!waitFor([&]{return cluster.received>=3 && logged("Heartbeat: Cluster ECU");})) return 9;
    auto nav=monitor.findChild<QListWidget*>();
    if(!nav || nav->count()!=5 || nav->item(1)->text()!="通信拓扑") return 14;
    // 在同一次真实会话中验证紧凑和宽屏布局，检查最小尺寸约束是否强制扩大窗口。
    for(auto size:{QSize(900,620),QSize(1366,850)}){
        QString suffix=size.width()==900?"-compact.png":".png";
        for(QWidget* window:QList<QWidget*>{&monitor,&power,&cluster}){
            window->resize(size);
            QCoreApplication::processEvents();
            if(window->size()!=size){qWarning()<<window->windowTitle()<<window->size();return 15;}
        }
        nav->setCurrentRow(0);
        QCoreApplication::processEvents();
        if(!monitor.grab().save(shots.filePath("gateway"+suffix)) ||
           !power.grab().save(shots.filePath("power"+suffix)) ||
           !cluster.grab().save(shots.filePath("cluster"+suffix))) return 10;
        nav->setCurrentRow(1);
        QCoreApplication::processEvents();
        if(!monitor.grab().save(shots.filePath("topology"+suffix))) return 16;
    }
    power.pause->setChecked(true);
    if(!waitFor([&]{return logged("Power ECU DEGRADED -> OFFLINE");},8000)) return 11;
    if(!waitFor([&]{auto labels=monitor.findChildren<QLabel*>();return std::any_of(labels.cbegin(),labels.cend(),
        [](QLabel* label){return label->text()=="●  OFFLINE";});})) return 17;
    if(!monitor.grab().save(shots.filePath("topology-offline.png"))) return 18;
    power.pause->setChecked(false);
    if(!waitFor([&]{return logged("Power ECU OFFLINE -> ONLINE");})) return 12;
    cluster.socket.abort();
    auto count=cluster.received;
    if(!waitFor([&]{return cluster.received>count;},6000)) return 13;
    power.toggleConnection();cluster.toggleConnection();
    gateway.terminate();gateway.waitForFinished();
    qInfo()<<"PASS: manual, periodic, timeout, recovery, reconnect, screenshots";
}
