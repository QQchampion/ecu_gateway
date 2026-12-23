/* 该文件作用：构建设备、拓扑、通信、协议与灯光页面，读取现有日志并隔离演示数据。 */
#include "Monitor.h"
#include "message/MessageJsonCodec.h"
#include "protocol/TcpFrameCodec.h"
#include <QHostAddress>
#include <sys/stat.h>
#include "Topology.h"

// 创建只读表格（输入：模型；输出：按行选择的表格视图）
static QTableView* makeTable(QStandardItemModel* model){
    auto view=new QTableView;
    view->setModel(model);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    view->setSelectionMode(QAbstractItemView::SingleSelection);
    view->verticalHeader()->hide();
    view->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    view->setAlternatingRowColors(true);
    view->setShowGrid(false);
    view->verticalHeader()->setDefaultSectionSize(36);
    view->horizontalHeader()->setMinimumSectionSize(112);
    return view;
}

// 创建五个页面（输入：无；输出：无返回值，启动演示和只读跟读定时器）
Monitor::Monitor(){
    setMinimumSize(900,620);
    resize(1120,720);
    // 原生标题由 WSL 窗口管理器绘制，中文标题在 Qt 内容区显示。
    setWindowTitle("ECU Gateway Monitor");
    auto root=new QWidget; setCentralWidget(root);
    auto shell=new QHBoxLayout(root); shell->setContentsMargins(16,16,16,16); shell->setSpacing(18);
    auto rail=new QVBoxLayout; shell->addLayout(rail,1);
    auto brand=new QLabel("ECU Gateway"); brand->setObjectName("brand");rail->addWidget(brand);
    auto nav=new QListWidget; nav->setMinimumWidth(156);nav->setMaximumWidth(240);nav->addItems({"设备监控","通信拓扑","通信监控","协议调试","设备控制"});rail->addWidget(nav);
    auto right=new QVBoxLayout;shell->addLayout(right,5);
    auto tools=new QHBoxLayout;right->addLayout(tools);
    sourceLabel_=new QLabel;sourceLabel_->setWordWrap(true);tools->addWidget(sourceLabel_,1);
    auto open=new QPushButton("打开 Gateway 日志"); auto demo=new QPushButton("切换到演示");
    tools->addWidget(open);tools->addWidget(demo);
    auto title=new QLabel;title->setObjectName("title");right->addWidget(title);
    auto pages=new QStackedWidget;right->addWidget(pages);
    pages->addWidget(devicesPage());
    pages->addWidget(new Topology(devices_));
    pages->addWidget(trafficPage());
    pages->addWidget(formPage(true));pages->addWidget(controlPage());
    connect(nav,&QListWidget::currentRowChanged,pages,&QStackedWidget::setCurrentIndex);
    connect(nav,&QListWidget::currentTextChanged,title,&QLabel::setText);nav->setCurrentRow(0);
    connect(open,&QPushButton::clicked,this,[this]{
        auto path=QFileDialog::getOpenFileName(this,"选择 Gateway 标准输出与错误日志");
        if(!path.isEmpty()) openLog(path);
    });
    connect(demo,&QPushButton::clicked,this,[this]{switchSource(true);});
    auto timer=new QTimer(this);
    connect(timer,&QTimer::timeout,this,[this]{
        if(!demo_){readLog();return;}
        static const QStringList examples={"Registered: Power ECU","Registered: Cluster ECU",
            "Heartbeat: Power ECU","STATUS: speed_kmh=60, rpm=2000, coolant_temp_c=85, engine_status=RUNNING",
            "UART received: src=BCM ECU dst=Gateway type=4 seq=18","State: Cluster ECU ONLINE -> DEGRADED",
            "State: Cluster ECU DEGRADED -> ONLINE"};
        if(demoStep_%4==0) ingest(examples.at((demoStep_/4)%examples.size()));
        demoStep_=(demoStep_+1)%(4*examples.size());
    });
    timer->start(250);
    auto heartbeat=new QTimer(this);
    heartbeat->setInterval(1000);
    // 连接成功后先登记外部客户端，后续沿用 Gateway 的 TCP 心跳机制。
    auto sendHeartbeat=[this]{
        if (++seq_==0) ++seq_;
        if (!sendControlMessage({message::DeviceId::EXTERNAL_CLIENT, message::DeviceId::GATEWAY,
                                 message::MessageType::HEARTBEAT, seq_, message::HeartbeatPayload{}}))
            controlSocket_.abort();
    };
    connect(heartbeat,&QTimer::timeout,this,sendHeartbeat);
    connect(&controlSocket_,&QTcpSocket::connected,this,[this,heartbeat,sendHeartbeat]{
        sendHeartbeat();
        if (controlSocket_.state()==QAbstractSocket::ConnectedState) heartbeat->start();
        updateControlButtons();
    });
    connect(&controlSocket_,&QTcpSocket::stateChanged,this,[this]{updateControlButtons();});
    connect(&controlSocket_,&QTcpSocket::readyRead,this,&Monitor::readControlResponses);
    connect(&controlSocket_,&QTcpSocket::errorOccurred,this,[this]{
        controlOutput_->appendPlainText("TCP 控制连接错误 · "+controlSocket_.errorString());
    });
    connect(&controlSocket_,&QTcpSocket::disconnected,this,[this,heartbeat]{
        heartbeat->stop();
        replyTimer_.stop();
        controlDecoder_.reset();
        if (pendingSeq_) controlOutput_->appendPlainText("连接断开，执行结果未知");
        pendingSeq_=0;
        for (auto label: lightStates_) label->setText("未知");
        updateControlButtons();
    });
    replyTimer_.setSingleShot(true);
    connect(&replyTimer_,&QTimer::timeout,this,[this]{
        controlOutput_->appendPlainText("等待 Gateway 响应超时，执行结果未知");
        controlSocket_.abort();
    });
    switchSource(true);
}

// 恢复四个观测槽位（输入：无；输出：无返回值，清空上一轮状态）
void Monitor::resetDevices(){
    devices_.removeRows(0,devices_.rowCount());
    for(const auto& name:QStringList{"Gateway","Power ECU","BCM ECU","Cluster ECU"}){
        QList<QStandardItem*> row;
        for(const auto& s:QStringList{name,"尚无记录","—","—"}) row<<new QStandardItem(s);
        devices_.appendRow(row);
    }
    for(auto card:cards_){
        card->setText("●  未知");
        card->setStyleSheet("color:#96a7bf");
    }
    notice_->clear();
}

// 切换来源（输入：是否演示；输出：无返回值，清理历史和模拟结果）
void Monitor::switchSource(bool demo){
    file_.close();partial_.clear();skipping_=false;demo_=demo;demoStep_=0;
    traffic_.removeRows(0,traffic_.rowCount());detail_->clear();resetDevices();
    controlSocket_.abort();
    pendingSeq_=0;
    replyTimer_.stop();
    controlDecoder_.reset();
    for (auto label: lightStates_) label->setText("未知");
    simulate_->setEnabled(demo);controlOutput_->clear();
    controlHint_->setText(demo?"演示模式 · 灯光请求只在本地模拟":"连接 Gateway 后可发送真实 BCM 灯光命令");
    updateControlButtons();
    sourceLabel_->setText(demo?"●  演示数据 · 本地模拟":"只读日志");
    if(demo) ingest("Gateway listening on 127.0.0.1:5000");
}

// 打开普通日志（输入：文件路径；输出：无返回值，打开失败给出原因）
void Monitor::openLog(const QString& path){
    switchSource(false);file_.setFileName(path);
    if(!QFileInfo(path).isFile() || !file_.open(QIODevice::ReadOnly)){
        sourceLabel_->setText("无法读取普通日志文件："+path);return;
    }
    sourceLabel_->setText("●  只读日志 · "+QFileInfo(path).fileName());
    sourceLabel_->setToolTip(path);readLog();
}

// 增量读取换行记录（输入：无；输出：无返回值，保留半行，每轮限制字节数）
void Monitor::readLog(){
    if(!file_.isOpen()) return;
    struct stat live{},opened{};
    if(::stat(QFile::encodeName(file_.fileName()).constData(),&live)==0 &&
       ::fstat(file_.handle(),&opened)==0 && (live.st_dev!=opened.st_dev || live.st_ino!=opened.st_ino)){
        auto path=file_.fileName();openLog(path);return;
    }
    if(file_.size()<file_.pos()){auto path=file_.fileName();openLog(path);return;}
    auto bytes=file_.read(8192);
    for(char c:bytes){
        if(c=='\n'){
            if(!skipping_) ingest(QString::fromUtf8(partial_).trimmed());
            skipping_=false;partial_.clear();
        }else if(!skipping_){
            if(partial_.size()<16384) partial_.append(c);
            else {partial_.clear();skipping_=true;}
        }
    }
}

// 更新一条记录（输入：原始日志；输出：无返回值，更新最近状态与可过滤消息）
void Monitor::ingest(const QString& line){
    if(line.isEmpty()) return;
    auto e=parseLog(line);auto time=QTime::currentTime().toString("HH:mm:ss.zzz");
    if(e.state=="已启动监听") resetDevices();
    for(int r=0;r<devices_.rowCount();++r){
        if(devices_.item(r,0)->text()!=e.source) continue;
        devices_.item(r,3)->setText(time);
        if(e.heartbeat) devices_.item(r,2)->setText(time);
        if(!e.state.isEmpty()){
            auto cell=devices_.item(r,1);
            if(cell->text()!=e.state) notice_->setText(e.source+"   "+cell->text()+" → "+e.state);
            auto color=statusColor(e.state);
            cards_.at(r)->setText("●  "+e.state);
            cards_.at(r)->setStyleSheet("color:"+color.name());
            cell->setText(e.state);
            cell->setForeground(color);
        }
    }
    QList<QStandardItem*> row;
    for(const auto& field:QStringList{time,e.channel,e.source,e.target,e.type,e.seq,e.result})
        row<<new QStandardItem(field.isEmpty()?"—":field);
    row[0]->setData(line,Qt::UserRole);
    if(traffic_.rowCount()>=2000) traffic_.removeRow(0);
    traffic_.appendRow(row);
    const int r=traffic_.rowCount()-1;
    trafficView_->setRowHidden(r,(deviceFilter_->currentIndex() && e.source!=deviceFilter_->currentText() && e.target!=deviceFilter_->currentText()) ||
        (typeFilter_->currentIndex() && e.type!=typeFilter_->currentText()) ||
        (channelFilter_->currentIndex() && e.channel!=channelFilter_->currentText()));
}

// 重新应用组合筛选（输入：无；输出：无返回值，保留未显示的记录）
void Monitor::filter(){
    for(int r=0;r<traffic_.rowCount();++r){
        auto value=[this,r](int c){return traffic_.item(r,c)->text();};
        trafficView_->setRowHidden(r,(deviceFilter_->currentIndex() && value(2)!=deviceFilter_->currentText() && value(3)!=deviceFilter_->currentText()) ||
            (typeFilter_->currentIndex() && value(4)!=typeFilter_->currentText()) ||
            (channelFilter_->currentIndex() && value(1)!=channelFilter_->currentText()));
    }
}

// 创建设备页面（输入：无；输出：设备快照及状态变化提示控件）
QWidget* Monitor::devicesPage(){
    auto page=new QWidget;auto layout=new QVBoxLayout(page);
    devices_.setHorizontalHeaderLabels({"设备","最后观测状态","观测到心跳","最近观测"});
    layout->setSpacing(16);
    auto cards=new QHBoxLayout;
    layout->addLayout(cards,1);
    const QStringList channels={"TCP  5000","TCP   /   01","UART   /   02","TCP   /   03"};
    for(auto name:{"Gateway","Power ECU","BCM ECU","Cluster ECU"}){
        auto group=new QGroupBox(name);
        auto box=new QVBoxLayout(group);
        auto state=new QLabel;
        state->setObjectName("status");
        box->addWidget(state);
        auto channel=new QLabel(channels.at(cards_.size()));
        channel->setObjectName("muted");
        box->addWidget(channel);
        cards_.append(state);
        cards->addWidget(group,1);
    }
    auto table=makeTable(&devices_);
    table->setColumnHidden(1,true);
    table->verticalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->setMinimumHeight(185);
    layout->addWidget(table,2);
    notice_=new QLabel;
    notice_->setObjectName("accent");
    layout->addWidget(notice_);
    auto note=new QLabel("时间取自本机读取日志的时刻。设备状态来自 Gateway 的状态日志。");
    note->setObjectName("muted");
    note->setWordWrap(true);
    layout->addWidget(note);
    return page;
}

// 创建通信页面（输入：无；输出：筛选、事件表和详情控件）
QWidget* Monitor::trafficPage(){
    auto page=new QWidget;auto layout=new QVBoxLayout(page);auto bar=new QHBoxLayout;layout->addLayout(bar);
    deviceFilter_=new QComboBox;deviceFilter_->addItems({"所有设备","Gateway","Power ECU","BCM ECU","Cluster ECU","External Client"});
    typeFilter_=new QComboBox;typeFilter_->addItems({"所有类型","HEARTBEAT","STATUS","CONTROL_REQ","CONTROL_RESP","路由","状态","监听","诊断"});
    channelFilter_=new QComboBox;channelFilter_->addItems({"所有通道","TCP","UART","Gateway"});
    for(auto box:{deviceFilter_,typeFilter_,channelFilter_}){
        bar->addWidget(box);connect(box,&QComboBox::currentIndexChanged,this,&Monitor::filter);
    }
    auto clear=new QPushButton("清空显示");bar->addWidget(clear);
    traffic_.setHorizontalHeaderLabels({"观测时间","通道","来源","目标","类型","seq","结果"});
    trafficView_=makeTable(&traffic_);layout->addWidget(trafficView_,3);
    detail_=new QPlainTextEdit;detail_->setReadOnly(true);detail_->setPlaceholderText("选中一行查看原始日志和已输出的载荷字段");layout->addWidget(detail_,1);
    connect(trafficView_->selectionModel(),&QItemSelectionModel::currentRowChanged,this,[this](const QModelIndex& i){
        detail_->setPlainText(i.isValid()?traffic_.item(i.row(),0)->data(Qt::UserRole).toString():QString());
    });
    connect(clear,&QPushButton::clicked,this,[this]{traffic_.removeRows(0,traffic_.rowCount());detail_->clear();});
    return page;
}

// 创建业务表单（输入：是否为协议调试页；输出：本地报文预览或模拟灯控页面）
QWidget* Monitor::formPage(bool debug){
    auto page=new QWidget;auto layout=new QVBoxLayout(page);
    auto hint=new QLabel(debug?"本地报文预览 · 使用现有业务字段":"");layout->addWidget(hint);
    auto form=new QFormLayout;layout->addLayout(form);
    auto kind=new QComboBox;kind->addItems({"STATUS","CONTROL_REQ"});
    if(debug) form->addRow("消息类型",kind);else {kind->setParent(page);kind->setCurrentIndex(1);kind->hide();}
    auto speed=new QDoubleSpinBox;speed->setRange(0,300);speed->setValue(60);
    auto rpm=new QSpinBox;rpm->setRange(0,10000);rpm->setValue(2000);
    auto temp=new QDoubleSpinBox;temp->setRange(-40,150);temp->setValue(85);
    auto engine=new QComboBox;engine->addItems({"RUNNING","STOPPED","STARTING","FAULT"});
    auto light=new QComboBox;light->addItems({"LOW_BEAM","HIGH_BEAM","POSITION"});
    auto state=new QComboBox;state->addItems({"ON","OFF"});
    form->addRow("车速 (km/h)",speed);form->addRow("转速 (rpm)",rpm);form->addRow("冷却液 (°C)",temp);
    form->addRow("发动机",engine);form->addRow("灯型",light);form->addRow("开关",state);
    auto fields=[=]{bool status=kind->currentIndex()==0;
        for(QWidget* w:QList<QWidget*>{speed,rpm,temp,engine}) form->setRowVisible(w,status);
        form->setRowVisible(light,!status);form->setRowVisible(state,!status);
    };
    fields();connect(kind,&QComboBox::currentIndexChanged,this,fields);
    auto action=new QPushButton(debug?"生成业务报文":"模拟灯光控制");layout->addWidget(action);
    auto output=new QPlainTextEdit;output->setReadOnly(true);layout->addWidget(output,1);
    if(!debug){simulate_=action;controlHint_=hint;controlOutput_=output;}
    connect(action,&QPushButton::clicked,this,[=]{
        bool status=kind->currentIndex()==0;
        QJsonObject payload=status?QJsonObject{{"speed_kmh",speed->value()},{"rpm",rpm->value()},{"coolant_temp_c",temp->value()},{"engine_status",engine->currentText()}}:
            QJsonObject{{"command","SET_LIGHT"},{"light",light->currentText()},{"state",state->currentText()}};
        if(++seq_==0) ++seq_;
        QJsonObject msg{{"src_id",status?1:5},{"dst_id",status?3:2},{"msg_type",status?1:2},{"seq",qint64(seq_)},{"payload",payload}};
        auto text=QString::fromUtf8(QJsonDocument(msg).toJson());
        if(!debug) text+="\n模拟回执 · "+light->currentText()+" "+state->currentText()+" · SUCCESS（仅本地演示）";
        output->setPlainText(text);
    });
    return page;
}

// 创建设备控制页（输入：无；输出：三路独立开关、连接按钮和响应显示）
QWidget* Monitor::controlPage(){
    auto page=new QWidget;
    auto layout=new QVBoxLayout(page);
    auto controls=new QGroupBox("实体 BCM");
    auto form=new QGridLayout(controls);
    connectControl_=new QPushButton("连接 Gateway 控制");
    form->addWidget(connectControl_,0,0,1,4);
    connect(connectControl_,&QPushButton::clicked,this,[this]{
        if (controlSocket_.state()==QAbstractSocket::UnconnectedState)
            controlSocket_.connectToHost(QHostAddress::LocalHost,5000);
        else
            controlSocket_.abort();
    });
    const QStringList names={"近光灯","远光灯","示宽灯"};
    for (std::size_t i=0;i<lightStates_.size();++i) {
        const int row=static_cast<int>(i)+1;
        form->addWidget(new QLabel(names.at(i)),row,0);
        lightStates_[i]=new QLabel("未知");
        form->addWidget(lightStates_[i],row,1);
        for (int on=0;on<2;++on) {
            auto button=new QPushButton(on?"开启":"关闭");
            lightButtons_[2*i+on]=button;
            form->addWidget(button,row,2+on);
            connect(button,&QPushButton::clicked,this,[this,i,on]{requestLight(i,on!=0);});
        }
    }
    layout->addWidget(controls);
    layout->addWidget(formPage(false),1);
    return page;
}

// 根据连接和在途请求更新按钮（输入：无；输出：无返回值，更新控制可用性）
void Monitor::updateControlButtons(){
    const auto state=controlSocket_.state();
    connectControl_->setEnabled(!demo_);
    connectControl_->setText(state==QAbstractSocket::UnconnectedState?"连接 Gateway 控制":"断开 Gateway 控制");
    for (auto button: lightButtons_)
        button->setEnabled(!demo_ && state==QAbstractSocket::ConnectedState && !pendingSeq_);
}

// 发送业务帧（输入：统一业务消息；输出：Qt TCP 缓冲区是否接收完整帧）
bool Monitor::sendControlMessage(const message::Message& message){
    auto json=message::serialize_message(message);
    auto frame=json?encode_tcp_frame(*json):std::nullopt;
    return frame && controlSocket_.write(reinterpret_cast<const char*>(frame->data()),frame->size())==qint64(frame->size());
}

// 请求灯光动作（输入：灯索引和期望开关；输出：无返回值，等待对应的真实结果）
void Monitor::requestLight(std::size_t light,bool on){
    using namespace message;
    if (demo_ || pendingSeq_ || controlSocket_.state()!=QAbstractSocket::ConnectedState) return;
    constexpr std::array lights{LightType::LOW_BEAM,LightType::HIGH_BEAM,LightType::POSITION};
    if (++seq_==0) ++seq_;
    const Message request{DeviceId::EXTERNAL_CLIENT,DeviceId::BCM_ECU,MessageType::CONTROL_REQ,seq_,
                          ControlReqPayload{ControlCommand::SET_LIGHT,lights[light],on?LightState::ON:LightState::OFF}};
    if (!sendControlMessage(request)) {
        controlOutput_->appendPlainText("控制请求发送失败");
        controlSocket_.abort();
        return;
    }
    pendingSeq_=seq_;
    pendingLight_=light;
    pendingOn_=on;
    replyTimer_.start(4000);
    ingest(QString("Control TCP: src=External Client dst=BCM ECU type=CONTROL_REQ seq=%1 result=已入队 %2")
           .arg(seq_).arg(QString::fromStdString(*serialize_message(request))));
    controlOutput_->appendPlainText(QString("请求 %1 已发送，等待响应").arg(seq_));
    updateControlButtons();
}

// 读取并匹配控制响应（输入：无；输出：无返回值，更新对应灯的结果和通信记录）
void Monitor::readControlResponses(){
    using namespace message;
    const auto bytes=controlSocket_.readAll();
    auto frames=controlDecoder_.feed(reinterpret_cast<const std::uint8_t*>(bytes.constData()),bytes.size());
    if (!frames) {
        controlOutput_->appendPlainText("Gateway 响应帧格式错误");
        controlSocket_.abort();
        return;
    }
    for (const auto& frame: *frames) {
        auto response=deserialize_message(frame);
        if (!response || !pendingSeq_ || response->seq!=pendingSeq_ ||
            response->dst_id!=DeviceId::EXTERNAL_CLIENT || response->msg_type!=MessageType::CONTROL_RESP ||
            (response->src_id!=DeviceId::BCM_ECU && response->src_id!=DeviceId::GATEWAY)) continue;
        const auto& result=std::get<ControlRespPayload>(response->payload);
        const bool bcm=response->src_id==DeviceId::BCM_ECU;
        const bool success=bcm && result.result==ControlResult::SUCCESS;
        const auto text=QString("%1 · %2 · 错误码 %3 %4")
            .arg(bcm?"BCM":"Gateway").arg(success?"成功":"失败")
            .arg(static_cast<unsigned>(result.error_code)).arg(QString::fromStdString(result.message));
        lightStates_[pendingLight_]->setText(success?(pendingOn_?"开":"关"):"未知");
        controlOutput_->appendPlainText(QString("请求 %1 · %2").arg(pendingSeq_).arg(text));
        ingest(QString("Control TCP: src=%1 dst=External Client type=CONTROL_RESP seq=%2 result=%3")
               .arg(bcm?"BCM ECU":"Gateway").arg(pendingSeq_).arg(text));
        pendingSeq_=0;
        replyTimer_.stop();
        updateControlButtons();
    }
}
