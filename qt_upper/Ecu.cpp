/* 该文件作用：以 Power 或 Cluster 身份与原网关通信，复用现有业务编码和 TCP 帧模块。 */
#include "Ecu.h"
#include "message/MessageJsonCodec.h"
#include "protocol/TcpFrameCodec.h"
#include <QHostAddress>
using namespace message;

// 创建独立模拟客户端（输入：是否为动力端；输出：无返回值，初始等待手动连接）
Ecu::Ecu(bool power):power_(power){
    setMinimumSize(840,620);
    resize(1060,740);
    setWindowTitle(power?"Power ECU Simulator":"Cluster ECU Dashboard");
    auto layout=new QVBoxLayout(this);
    layout->setContentsMargins(25,18,25,20);
    layout->setSpacing(12);
    auto header=new QHBoxLayout;
    layout->addLayout(header);
    auto title=new QLabel(power?"POWER   /   动力模拟台":"CLUSTER   /   数字仪表");
    title->setObjectName("brand");
    header->addWidget(title,1);
    link_=new QLabel("●  未连接");
    link_->setObjectName("muted");
    header->addWidget(link_);
    connect_=new QPushButton("连接 Gateway");
    connect_->setObjectName("primary");
    header->addWidget(connect_);
    auto tools=new QHBoxLayout;
    layout->addLayout(tools);
    tools->addWidget(new QLabel(power?"TCP   127.0.0.1:5000     /     ID 01":"TCP   127.0.0.1:5000     /     ID 03"));
    tools->addStretch();
    tools->addWidget(new QLabel("同一设备 ID 仅允许一个客户端     ·     心跳 1 s"));
    pause=new QCheckBox("暂停心跳");
    tools->addWidget(pause);
    if(power) makePower(layout);
    else{
        dashboard=new Dashboard;
        dashboard->setMinimumSize(720,284);
        layout->addWidget(dashboard,3);
    }
    auto caption=new QLabel("通信记录   ·   最近 200 条");
    caption->setObjectName("muted");
    layout->addWidget(caption);
    history_=new QPlainTextEdit;
    history_->setReadOnly(true);
    history_->setMinimumHeight(94);
    history_->setMaximumBlockCount(200);
    history_->setPlaceholderText("连接后在这里查看业务消息和链路事件");
    layout->addWidget(history_,1);
    retry_.setSingleShot(true);
    connect(&retry_,&QTimer::timeout,this,&Ecu::connectPeer);
    connect(connect_,&QPushButton::clicked,this,&Ecu::toggleConnection);
    connect(&socket,&QTcpSocket::connected,this,[this]{
        link_->setStyleSheet("color:#50dec1;font-weight:bold;");
        link_->setText("●  TCP 已连接");
        record("TCP 连接建立，首帧发送注册心跳");
        send(MessageType::HEARTBEAT);
        ticks_.start(1000);
    });
    connect(&socket,&QTcpSocket::disconnected,this,[this]{
        link_->setStyleSheet("color:#f7b867;");
        ticks_.stop();
        decoder_.reset();
        if(dashboard){dashboard->sample.reset();dashboard->update();}
        link_->setText(wanted_?"断开 · 等待重连":"已断开");
        record("连接已关闭，请检查设备 ID 是否被占用");
        if(wanted_) retry_.start(2500);
    });
    connect(&socket,&QTcpSocket::errorOccurred,this,[this]{
        record(socket.errorString());
        if(wanted_){link_->setText("连接异常 · 等待重连");retry_.start(2500);}
    });
    connect(&socket,&QTcpSocket::readyRead,this,&Ecu::readFrames);
    connect(&ticks_,&QTimer::timeout,this,[this]{
        if(!pause->isChecked()) send(MessageType::HEARTBEAT);
        if(power_ && automatic->isChecked()) report();
        if(dashboard && dashboard->sample && age_.elapsed()>=3000){
            dashboard->stale=true;
            dashboard->update();
        }
    });
}

// 切换用户连接意图（输入：无；输出：无返回值，主动断开取消重试）
void Ecu::toggleConnection(){
    wanted_=!wanted_;
    connect_->setText(wanted_?"断开连接":"连接 Gateway");
    if(wanted_) connectPeer();
    else{
        retry_.stop();
        socket.abort();
        link_->setText("已断开");
    }
}

// 异步连接固定本机业务端口（输入：无；输出：无返回值）
void Ecu::connectPeer(){
    if(!wanted_ || socket.state()!=QAbstractSocket::UnconnectedState) return;
    link_->setStyleSheet("color:#f7b867;");
    link_->setText("连接中");
    socket.connectToHost(QHostAddress::LocalHost,5000);
}

// 记录带时间的本机事件（输入：消息摘要；输出：无返回值）
void Ecu::record(const QString& text){
    history_->appendPlainText(QTime::currentTime().toString("HH:mm:ss.zzz   ")+text);
}

// 上报动力状态（输入：无；输出：无返回值，断开时仅提示）
void Ecu::report(){
    if(power_) send(MessageType::STATUS);
}

// 使用原编码器发送心跳或 STATUS（输入：业务类型；输出：无返回值，写入结果记录到窗口）
void Ecu::send(MessageType type){
    if(socket.state()!=QAbstractSocket::ConnectedState){record("未连接，未发送");return;}
    if(socket.bytesToWrite()>65536){record("发送缓冲已满，跳过本次发送");return;}
    if(++seq_==0) ++seq_;
    Message msg{power_?DeviceId::POWER_ECU:DeviceId::CLUSTER_ECU,DeviceId::GATEWAY,type,seq_,HeartbeatPayload{}};
    if(type==MessageType::STATUS){
        msg.dst_id=DeviceId::CLUSTER_ECU;
        msg.payload=StatusPayload{speed_->value(),uint32_t(rpm_->value()),temp_->value(),EngineStatus(engine_->currentIndex())};
    }
    auto json=serialize_message(msg);
    auto frame=json?encode_tcp_frame(*json):std::nullopt;
    if(!frame || socket.write(reinterpret_cast<const char*>(frame->data()),frame->size())!=qint64(frame->size())){
        record("编码或写入失败");
        socket.abort();
        return;
    }
    record("TX 已入队   "+QString::fromStdString(*json));
}

// 校验增量解帧结果（输入：无；输出：无返回值，只有合法 Power 状态能刷新仪表）
void Ecu::readFrames(){
    auto bytes=socket.readAll();
    auto frames=decoder_.feed(reinterpret_cast<const uint8_t*>(bytes.constData()),bytes.size());
    if(!frames){record("长度帧错误");socket.abort();return;}
    for(const auto& body:*frames){
        auto msg=deserialize_message(body);
        if(power_ || !msg || msg->src_id!=DeviceId::POWER_ECU || msg->dst_id!=DeviceId::CLUSTER_ECU ||
           msg->msg_type!=MessageType::STATUS){record("忽略非法消息");continue;}
        dashboard->sample=std::get<StatusPayload>(msg->payload);
        dashboard->stale=false;
        ++received;
        age_.restart();
        dashboard->update();
        record("RX   "+QString::fromStdString(body));
    }
}

// 创建同步的滑块和数值框（输入：父布局；输出：无返回值，保存上报控件）
void Ecu::makePower(QVBoxLayout* layout){
    auto group=new QGroupBox("车辆参数    /    Power ECU → Cluster ECU");
    auto grid=new QGridLayout(group);
    grid->setHorizontalSpacing(24);
    auto parameter=[grid](int row,QString name,int low,int high,int value){
        auto spin=new QDoubleSpinBox;
        spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
        spin->setAlignment(Qt::AlignCenter);
        spin->setStyleSheet("font-size:19px;font-weight:bold;color:#6ce4d3;");
        spin->setDecimals(row==1?0:1);
        spin->setRange(low,high);
        auto slider=new QSlider(Qt::Horizontal);
        slider->setRange(low,high);
        connect(slider,&QSlider::valueChanged,spin,&QDoubleSpinBox::setValue);
        connect(spin,&QDoubleSpinBox::valueChanged,slider,[slider](double v){
            QSignalBlocker guard(slider);
            slider->setValue(qRound(v));
        });
        spin->setValue(value);
        grid->addWidget(new QLabel(name),row,0);
        grid->addWidget(slider,row,1);
        grid->addWidget(spin,row,2);
        return spin;
    };
    speed_=parameter(0,"车速    km/h",0,300,88);
    rpm_=parameter(1,"转速    rpm",0,10000,2600);
    temp_=parameter(2,"水温    °C",-40,150,86);
    engine_=new QComboBox;
    engine_->addItems({"STOPPED","STARTING","RUNNING","FAULT"});
    engine_->setCurrentIndex(2);
    grid->addWidget(new QLabel("发动机状态"),3,0);
    grid->addWidget(engine_,3,1,1,2);
    grid->setColumnStretch(1,1);
    layout->addWidget(group,2);
    auto actions=new QHBoxLayout;
    automatic=new QCheckBox("自动上报   /   每秒一次");
    actions->addWidget(automatic);
    actions->addStretch();
    auto once=new QPushButton("立即上报 STATUS");
    once->setObjectName("primary");
    actions->addWidget(once);
    connect(once,&QPushButton::clicked,this,&Ecu::report);
    layout->addLayout(actions);
}

// 绘制车速、转速和中央水温区（输入：重绘事件；输出：无返回值，过期数据灰显）
void Dashboard::paintEvent(QPaintEvent*){
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QRadialGradient glow(rect().center(),width()*0.56);
    glow.setColorAt(0,QColor("#132641"));
    glow.setColorAt(1,QColor("#070e19"));
    p.setPen(QColor("#273a52"));
    p.setBrush(glow);
    p.drawRoundedRect(rect().adjusted(1,1,-1,-1),16,16);
    p.translate(width()/2.,height()/2.);
    double ratio=qMin(width()/940.,height()/340.);
    p.scale(ratio,ratio);
    auto label=[&](QRectF area,QString text,int size,QColor color){
        auto font=p.font();font.setPixelSize(size);font.setBold(size>=25);p.setFont(font);
        p.setPen(color);p.drawText(area,Qt::AlignCenter,text);
    };
    QColor muted("#8297ae"),white("#edf6ff"),mint("#53e5cc");
    auto dial=[&](int x,double value,int maximum,QString unit,QColor color){
        if(stale) color=muted;
        p.save();p.translate(x,0);
        QRectF ring(-128,-128,256,256);
        p.setPen(QPen(QColor("#23344b"),10,Qt::SolidLine,Qt::RoundCap));
        p.drawArc(ring,220*16,-260*16);
        p.setPen(QPen(color,10,Qt::SolidLine,Qt::RoundCap));
        if(sample) p.drawArc(ring,220*16,-int(260*16*qBound(0.,value/maximum,1.)));
        for(int i=0;i<=40;++i){
            p.save();p.rotate(-130+i*6.5);
            p.setPen(QPen(i%5?muted:white,i%5?1:2));
            p.drawLine(0,-114,0,i%5?-109:-102);p.restore();
        }
        if(sample){
            // 刻度和指针使用同一角度换算，读数超过量程时指针停在边界。
            p.save();
            p.rotate(-130+260*qBound(0.,value/maximum,1.));
            p.setBrush(color);
            p.setPen(Qt::NoPen);
            p.drawPolygon(QPolygonF{{-5,-94},{5,-94},{0,-112}});
            p.restore();
        }
        label({-116,-58,232,92},sample?QString::number(value,'f',0):"—",60,stale?muted:white);
        label({-90,26,180,34},unit,18,color);
        label({-70,93,140,36},QString("0  –  %1").arg(maximum),14,muted);
        p.restore();
    };
    auto values=sample.value_or(StatusPayload{});
    dial(-287,values.speed_kmh,300,"km/h",mint);
    dial(287,values.rpm,10000,"rpm",QColor("#61acff"));
    label({-135,-97,270,32},"发动机",16,muted);
    label({-135,-65,270,46},sample?QStringList{"STOPPED","STARTING","RUNNING","FAULT"}.value(int(values.engine_status)):"—",27,stale?muted:mint);
    label({-115,0,230,38},sample?QString::number(values.coolant_temp_c,'f',1)+" °C":"—",26,stale?muted:white);
    label({-120,40,240,28},"冷却液温度",15,muted);
    label({-120,96,240,32},!sample?"等待车辆数据":stale?"数据已过期":"●  已接收 STATUS",14,stale?muted:mint);
}
