/* 该文件作用：构建设备、拓扑、通信、协议与灯光页面，同步实时日志与 TCP 会话。 */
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

// 创建监控窗口（输入：无；输出：无返回值，异步连接本机网关）
Monitor::Monitor(){
    resize(1120,720);
    setWindowTitle("ECU Gateway Monitor");
    auto root=new QWidget;
    setCentralWidget(root);
    auto shell=new QHBoxLayout(root);
    rail_=new QWidget;
    auto rail=new QVBoxLayout(rail_);
    rail->setContentsMargins(0,0,0,0);
    shell->addWidget(rail_);
    auto brand=new QLabel("ECU Gateway");
    brand->setObjectName("brand");
    rail->addWidget(brand);
    const QStringList names={"设备监控","通信拓扑","通信监控","协议调试","设备控制"};
    nav_=new QListWidget;
    nav_->addItems(names);
    rail->addWidget(nav_);
    auto right=new QVBoxLayout;
    shell->addLayout(right,1);
    auto tools=new QHBoxLayout;
    right->addLayout(tools);
    compact_=new QComboBox;
    compact_->addItems(names);
    tools->addWidget(compact_);
    auto title=new QLabel;
    title->setObjectName("title");
    tools->addWidget(title);
    tools->addStretch();
    auto open=new QPushButton("打开日志");
    tools->addWidget(open);
    zoom_=new QComboBox;
    zoom_->setObjectName("zoom");
    zoom_->addItems({"75%","90%","100%","110%","125%","150%"});
    zoom_->setCurrentIndex(2);
    tools->addWidget(zoom_);
    auto status=new QHBoxLayout;
    right->addLayout(status);
    connection_=new QLabel;
    connection_->setObjectName("accent");
    connection_->setWordWrap(true);
    status->addWidget(connection_,1);
    sourceLabel_=new QLabel;
    sourceLabel_->setObjectName("muted");
    sourceLabel_->setWordWrap(true);
    status->addWidget(sourceLabel_,1);
    auto pages=new QStackedWidget;
    right->addWidget(pages,1);
    // 各页独立滚动，隐藏页的最小尺寸不限制窗口。
    for(auto content:QList<QWidget*>{devicesPage(),new Topology(devices_),trafficPage(),formPage(),controlPage()}){
        auto scroll=new QScrollArea;
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setWidget(content);
        pages->addWidget(scroll);
    }
    connect(nav_,&QListWidget::currentRowChanged,pages,&QStackedWidget::setCurrentIndex);
    connect(pages,&QStackedWidget::currentChanged,this,[this](int page){
        // 隐藏页没有可用的视口尺寸，切回时再定位到最近的请求和结果。
        if(page==4) QTimer::singleShot(0,this,[this]{
            controlOutput_->verticalScrollBar()->setValue(controlOutput_->verticalScrollBar()->maximum());
        });
    });
    connect(nav_,&QListWidget::currentRowChanged,compact_,&QComboBox::setCurrentIndex);
    connect(compact_,&QComboBox::currentIndexChanged,nav_,qOverload<int>(&QListWidget::setCurrentRow));
    connect(nav_,&QListWidget::currentTextChanged,title,&QLabel::setText);
    nav_->setCurrentRow(0);
    connect(open,&QPushButton::clicked,this,[this]{
        auto path=QFileDialog::getOpenFileName(this,"选择 Gateway 实时日志");
        if(!path.isEmpty()) openLog(path);
    });
    connect(zoom_,&QComboBox::currentIndexChanged,this,&Monitor::applyZoom);
    applyZoom();
    qApp->installEventFilter(this);
    resetDevices();
    retry_.setSingleShot(true);
    connect(&retry_,&QTimer::timeout,this,&Monitor::connectGateway);
    auto timer=new QTimer(this);
    connect(timer,&QTimer::timeout,this,[this]{readLog();checkFreshness();});
    timer->start(150);
    auto heartbeat=new QTimer(this);
    heartbeat->setInterval(1000);
    auto sendHeartbeat=[this]{
        if (++seq_==0) ++seq_;
        if (controlSocket_.bytesToWrite()>65536 ||
            !sendControlMessage({message::DeviceId::EXTERNAL_CLIENT,message::DeviceId::GATEWAY,
                                 message::MessageType::HEARTBEAT,seq_,message::HeartbeatPayload{}}))
            controlSocket_.abort();
    };
    connect(heartbeat,&QTimer::timeout,this,sendHeartbeat);
    connect(&controlSocket_,&QTcpSocket::connected,this,[this,heartbeat,sendHeartbeat]{
        retry_.stop();
        connection_->setToolTip({});
        // 跳过断线期间的日志，防止把上一次运行的上线记录用于新连接。
        if(file_.isOpen()) openLog(file_.fileName());
        setState(0,"已连接");
        sendHeartbeat();
        if(controlSocket_.state()==QAbstractSocket::ConnectedState) heartbeat->start();
        updateControlButtons();
    });
    connect(&controlSocket_,&QTcpSocket::readyRead,this,&Monitor::readControlResponses);
    connect(&controlSocket_,&QTcpSocket::errorOccurred,this,[this]{
        connection_->setToolTip(controlSocket_.errorString());
        if(controlSocket_.state()==QAbstractSocket::UnconnectedState && automatic_ && !retry_.isActive())
            retry_.start(2000);
    });
    // 拒绝连接也会进入未连接状态，此时未必发出 disconnected。
    connect(&controlSocket_,&QTcpSocket::stateChanged,this,[this,heartbeat](auto state){
        if(state==QAbstractSocket::UnconnectedState){
            heartbeat->stop();
            replyTimer_.stop();
            controlDecoder_.reset();
            if(pendingSeq_) controlOutput_->appendPlainText("连接中断，执行结果未知");
            pendingSeq_=0;
            resetDevices();
            if(automatic_) retry_.start(2000);
        }
        updateControlButtons();
    });
    replyTimer_.setSingleShot(true);
    connect(&replyTimer_,&QTimer::timeout,this,[this]{
        controlOutput_->appendPlainText("等待 Gateway 响应超时，执行结果未知");
        controlSocket_.abort();
    });
    openLog("/tmp/ecu-gateway.log");
    retry_.start(0);
}

// 在模型销毁前解除套接字回调（输入：无；输出：无返回值，停止重连）
Monitor::~Monitor(){
    qApp->removeEventFilter(this);
    controlSocket_.disconnect(this);
    controlSocket_.abort();
}

// 建立唯一控制会话（输入：无；输出：无返回值，成功后发送注册心跳）
void Monitor::connectGateway(){
    if(automatic_ && controlSocket_.state()==QAbstractSocket::UnconnectedState)
        controlSocket_.connectToHost(QHostAddress::LocalHost,5000);
}

// 清除会话观测值（输入：无；输出：无返回值，旧状态不可再用于控制）
void Monitor::resetDevices(){
    registration_.invalidate();
    if(!devices_.rowCount()){
        for(auto name:{"Gateway","Power ECU","BCM ECU","Cluster ECU"}){
            QList<QStandardItem*> row;
            for(auto s:{name,"","—","—"}) row<<new QStandardItem(s);
            devices_.appendRow(row);
        }
    }
    for(int r=0;r<4;++r){
        beats_[r].invalidate();
        devices_.item(r,2)->setText("—");
        devices_.item(r,3)->setText("—");
        setState(r,r==0?(controlSocket_.state()==QAbstractSocket::ConnectedState?"已连接":"未连接"):"未知");
    }
    for(auto label:lightStates_) label->setText("未知");
    changes_->clear();
    updateControlButtons();
}

// 统一更新状态表和卡片（输入：设备行号、状态；输出：无返回值，拓扑同步重绘）
void Monitor::setState(int row,const QString& state){
    auto cell=devices_.item(row,1);
    if(cell->text()==state) return;
    changes_->appendPlainText(QTime::currentTime().toString("HH:mm:ss")+"    "+
                              devices_.item(row,0)->text()+"    "+cell->text()+" → "+state);
    auto color=statusColor(state);
    cards_[row]->setText("●  "+state);
    cards_[row]->setStyleSheet("color:"+color.name());
    cell->setText(state);
    cell->setForeground(color);
    if(row==2 && state!="ONLINE"){
        for(auto label:lightStates_) label->setText("未知");
    }
}

// 防止日志中断后保留旧状态（输入：无；输出：无返回值，失去依据时标为未知）
void Monitor::checkFreshness(){
    if(registration_.isValid() && registration_.elapsed()>3500) resetDevices();
    for(int r=1;r<4;++r){
        auto state=devices_.item(r,1)->text();
        if(beats_[r].isValid() && beats_[r].elapsed()>(state=="DEGRADED"?6800:3800)
           && (state=="ONLINE" || state=="DEGRADED")){
            setState(r,"未知");
            beats_[r].invalidate();
        }
    }
    updateControlButtons();
}

// 从当前末尾开始跟读（输入：普通日志路径；输出：无返回值，文件缺失时定时等待）
void Monitor::openLog(const QString& path){
    file_.close();
    file_.setFileName(path);
    partial_.clear();
    anchor_.clear();
    skipping_=false;
    resetDevices();
    sourceLabel_->setToolTip(path);
    if(!QFileInfo(path).isFile() || !file_.open(QIODevice::ReadOnly|QIODevice::Unbuffered)){
        sourceLabel_->setText("等待日志 · 检查文件路径");
        return;
    }
    file_.seek(qMax<qint64>(0,file_.size()-64));
    anchor_=file_.read(64);
    skipping_=!anchor_.isEmpty() && !anchor_.endsWith('\n');
    sourceLabel_->setText("跟读 · "+QFileInfo(path).fileName().left(32));
}

// 分批读取当前日志（输入：无；输出：无返回值，文件替换、截断或积压时重新同步）
void Monitor::readLog(){
    const auto path=file_.fileName();
    if(!file_.isOpen()){
        const QFileInfo candidate(path);
        if(candidate.isFile() && candidate.isReadable()) openLog(path);
        return;
    }
    struct stat live{},opened{};
    const auto pos=file_.pos();
    if(::stat(QFile::encodeName(path).constData(),&live)!=0 || ::fstat(file_.handle(),&opened)!=0 ||
       live.st_dev!=opened.st_dev || live.st_ino!=opened.st_ino || live.st_size<pos ||
       live.st_size-pos>65536 || !file_.seek(pos-anchor_.size()) || file_.read(anchor_.size())!=anchor_){
        openLog(path);
        if(live.st_size-pos>65536) ingest("日志积压超过 64 KiB，已跳至末尾等待新心跳");
        return;
    }
    // 限制单次解析的行数，防止大量极短日志长时间占用 GUI 线程。
    auto bytes=file_.read(16384);
    int lines=0;
    for(int i=0;i<bytes.size();++i){
        if(bytes[i]=='\n' && ++lines==200){
            bytes.truncate(i+1);
            file_.seek(pos+bytes.size());
            break;
        }
    }
    if(file_.error()!=QFileDevice::NoError){openLog(path);return;}
    anchor_=(anchor_+bytes).right(64);
    const auto scroll=trafficView_->verticalScrollBar();
    const bool follow=scroll->value()==scroll->maximum();
    for(char c:bytes){
        if(c=='\n'){
            if(!skipping_) ingest(QString::fromUtf8(partial_).trimmed());
            skipping_=false;
            partial_.clear();
        }else if(!skipping_){
            if(partial_.size()<16384) partial_.append(c);
            else {partial_.clear();skipping_=true;}
        }
    }
    if(follow && !bytes.isEmpty() && trafficView_->isVisible()) trafficView_->scrollToBottom();
}

// 更新实时观测记录（输入：完整日志行；输出：无返回值，业务回执不代替设备心跳）
void Monitor::ingest(const QString& line){
    if(line.isEmpty()) return;
    auto e=parseLog(line);
    auto time=QTime::currentTime().toString("HH:mm:ss.zzz");
    if(controlSocket_.state()==QAbstractSocket::ConnectedState){
        if(e.state=="已启动监听") resetDevices();
        if(e.source=="External Client" && (e.state=="OFFLINE" || e.state=="DEGRADED")) resetDevices();
        if(e.source=="External Client" && e.heartbeat){
            registration_.start();
            setState(0,"ONLINE");
            devices_.item(0,3)->setText(time);
        }
        for(int r=1;r<4;++r){
            if(devices_.item(r,0)->text()!=e.source) continue;
            devices_.item(r,3)->setText(time);
            if(e.heartbeat){
                // 中途接入可能错过注册，只有连续两次实时心跳才可补齐未知状态。
                if(devices_.item(r,1)->text()=="未知" && beats_[r].isValid() &&
                   beats_[r].elapsed()<=3000 && registration_.isValid()) setState(r,"ONLINE");
                beats_[r].start();
                devices_.item(r,2)->setText(time);
            }
            if(!e.state.isEmpty()){
                if(e.state=="OFFLINE") beats_[r].invalidate();
                if(e.state!="ONLINE" || registration_.isValid()) setState(r,e.state);
            }
        }
    }
    QList<QStandardItem*> row;
    for(const auto& field:QStringList{time,e.channel,e.source,e.target,e.type,e.seq,e.result})
        row<<new QStandardItem(field.isEmpty()?"—":field);
    row[0]->setData(line,Qt::UserRole);
    row.last()->setToolTip(e.result);
    if(e.type=="CONTROL_REQ" && e.channel=="TCP") row.last()->setText("已入队");
    if(e.type=="CONTROL_RESP" && e.channel=="TCP") row.last()->setText(e.result.section(" · ",1,1));
    if(traffic_.rowCount()>=2000) traffic_.removeRows(0,100);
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
    cardsGrid_=new QGridLayout;
    layout->addLayout(cardsGrid_);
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
        groups_.append(group);
        cardsGrid_->addWidget(group,0,groups_.size()-1);
    }
    auto table=makeTable(&devices_);
    table->setColumnHidden(1,true);
    table->verticalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->setMinimumHeight(185);
    layout->addWidget(table,2);
    layout->addWidget(new QLabel("最近状态变化"));
    changes_=new QPlainTextEdit;
    changes_->setReadOnly(true);
    changes_->setMaximumBlockCount(100);
    changes_->setPlaceholderText("等待当前会话的设备记录");
    layout->addWidget(changes_,1);
    auto note=new QLabel("时间为本机读取时间。中途接入需等待连续心跳，日志失效时状态为未知。");
    note->setObjectName("muted");
    note->setWordWrap(true);
    layout->addWidget(note);
    return page;
}

// 创建通信页面（输入：无；输出：筛选、事件表和详情控件）
QWidget* Monitor::trafficPage(){
    auto page=new QWidget;auto layout=new QVBoxLayout(page);auto bar=new QHBoxLayout;layout->addLayout(bar);filters_=bar;
    deviceFilter_=new QComboBox;deviceFilter_->addItems({"所有设备","Gateway","Power ECU","BCM ECU","Cluster ECU","External Client"});
    typeFilter_=new QComboBox;typeFilter_->addItems({"所有类型","HEARTBEAT","STATUS","CONTROL_REQ","CONTROL_RESP","路由","状态","监听","诊断"});
    channelFilter_=new QComboBox;channelFilter_->addItems({"所有通道","TCP","UART","Gateway"});
    for(auto box:{deviceFilter_,typeFilter_,channelFilter_}){
        bar->addWidget(box);connect(box,&QComboBox::currentIndexChanged,this,&Monitor::filter);
    }
    auto clear=new QPushButton("清空显示");bar->addWidget(clear);
    traffic_.setHorizontalHeaderLabels({"观测时间","通道","来源","目标","类型","seq","结果"});
    trafficView_=makeTable(&traffic_);layout->addWidget(trafficView_,3);
    trafficView_->setMinimumHeight(160);
    detail_=new QPlainTextEdit;detail_->setReadOnly(true);detail_->setPlaceholderText("选中一行查看原始日志和已输出的载荷字段");layout->addWidget(detail_,1);
    connect(trafficView_->selectionModel(),&QItemSelectionModel::currentRowChanged,this,[this](const QModelIndex& i){
        detail_->setPlainText(i.isValid()?traffic_.item(i.row(),0)->data(Qt::UserRole).toString():QString());
    });
    connect(clear,&QPushButton::clicked,this,[this]{traffic_.removeRows(0,traffic_.rowCount());detail_->clear();});
    return page;
}

// 创建业务表单（输入：无；输出：仅本地预览的协议页面）
QWidget* Monitor::formPage(){
    auto page=new QWidget;auto layout=new QVBoxLayout(page);
    preview_=layout;
    auto inputs=new QVBoxLayout;
    layout->addLayout(inputs,1);
    auto hint=new QLabel("仅预览 JSON，不发送到 Gateway");inputs->addWidget(hint);
    auto form=new QFormLayout;inputs->addLayout(form);
    auto kind=new QComboBox;kind->addItems({"STATUS","CONTROL_REQ"});
    form->addRow("消息类型",kind);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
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
    auto action=new QPushButton("生成业务报文");inputs->addWidget(action);
    inputs->addStretch();
    auto output=new QPlainTextEdit;output->setPlaceholderText("生成后在这里查看 JSON");output->setReadOnly(true);layout->addWidget(output,1);
    connect(action,&QPushButton::clicked,this,[=]{
        bool status=kind->currentIndex()==0;
        QJsonObject payload=status?QJsonObject{{"speed_kmh",speed->value()},{"rpm",rpm->value()},{"coolant_temp_c",temp->value()},{"engine_status",engine->currentText()}}:
            QJsonObject{{"command","SET_LIGHT"},{"light",light->currentText()},{"state",state->currentText()}};
        if(++seq_==0) ++seq_;
        QJsonObject msg{{"src_id",status?1:5},{"dst_id",status?3:2},{"msg_type",status?1:2},{"seq",qint64(seq_)},{"payload",payload}};
        auto text=QString::fromUtf8(QJsonDocument(msg).toJson());
        output->setPlainText(text);
    });
    return page;
}

// 创建设备控制页（输入：无；输出：三路独立开关、连接按钮和响应显示）
QWidget* Monitor::controlPage(){
    auto page=new QWidget;
    auto layout=new QVBoxLayout(page);
    auto controls=new QGroupBox("BCM 灯光控制");
    auto form=new QGridLayout(controls);
    connectControl_=new QPushButton("连接 Gateway 控制");
    form->addWidget(connectControl_,0,0,1,4);
    connect(connectControl_,&QPushButton::clicked,this,[this]{
        automatic_=!automatic_;
        retry_.stop();
        if(automatic_) connectGateway();
        else controlSocket_.abort();
        updateControlButtons();
    });
    const QStringList names={"近光灯 · 红","远光灯 · 绿","示宽灯 · 蓝"};
    for (std::size_t i=0;i<lightStates_.size();++i) {
        const int row=static_cast<int>(i)+1;
        form->addWidget(new QLabel(names.at(i)),row,0);
        lightStates_[i]=new QLabel("未知");
        lightStates_[i]->setObjectName(QString("light%1").arg(i));
        form->addWidget(lightStates_[i],row,1);
        for (int on=0;on<2;++on) {
            auto button=new QPushButton(on?"开启":"关闭");
            lightButtons_[2*i+on]=button;
            if(on) button->setObjectName("primary");
            form->addWidget(button,row,2+on);
            connect(button,&QPushButton::clicked,this,[this,i,on]{requestLight(i,on!=0);});
        }
    }
    layout->addWidget(controls);
    controlHint_=new QLabel;
    controlHint_->setWordWrap(true);
    layout->addWidget(controlHint_);
    controlOutput_=new QPlainTextEdit;
    controlOutput_->setReadOnly(true);
    connect(controlOutput_,&QPlainTextEdit::textChanged,this,[this]{
        controlOutput_->moveCursor(QTextCursor::End);
    });
    controlOutput_->setMaximumBlockCount(300);
    controlOutput_->setPlaceholderText("等待灯光操作。仅 BCM 成功回执可确认开关状态。");
    layout->addWidget(controlOutput_,1);
    return page;
}

// 根据连接和在途请求更新按钮（输入：无；输出：无返回值，更新控制可用性）
void Monitor::updateControlButtons(){
    const auto state=controlSocket_.state();
    const bool connected=state==QAbstractSocket::ConnectedState;
    const auto bcm=devices_.item(2,1)->text();
    const bool ready=connected && bcm=="ONLINE" && registration_.isValid();
    connectControl_->setText(automatic_?"断开并暂停重连":"连接 Gateway 控制");
    connection_->setText(!automatic_?"TCP 已暂停":!connected?"TCP 未连接 · 自动重试":
                         registration_.isValid()?"TCP 已连接 · 05 已登记":"TCP 已连接 · 等待登记日志");
    controlHint_->setText(pendingSeq_?QString("请求 %1 处理中").arg(pendingSeq_):
        !connected?"等待 Gateway 连接":!registration_.isValid()?"请确认正在跟读当前 Gateway 日志，且没有其他 05 客户端":
        ready?"BCM 在线 · 灯态以最近一次成功响应为准":"BCM "+bcm+" · 等待在线确认");
    for(auto button: lightButtons_) button->setEnabled(ready && !pendingSeq_);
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
    // 发送前复查会话与心跳，避免从过期的按钮状态启动请求。
    checkFreshness();
    if(pendingSeq_ || controlSocket_.state()!=QAbstractSocket::ConnectedState ||
       !registration_.isValid() || devices_.item(2,1)->text()!="ONLINE") return;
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
    lightStates_[light]->setText("处理中");
    replyTimer_.start(4000);
    ingest(QString("Control TCP: src=External Client dst=BCM ECU type=CONTROL_REQ seq=%1 result=已入队 %2")
           .arg(seq_).arg(QString::fromStdString(*serialize_message(request))));
    controlOutput_->appendPlainText(QString("请求 %1 · %2 %3 · 已入队，等待响应").arg(seq_).arg(QStringList{"近光灯","远光灯","示宽灯"}.at(light),on?"开启":"关闭"));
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
        const bool success=bcm && result.result==ControlResult::SUCCESS && result.error_code==ErrorCode::SUCCESS;
        const auto code=static_cast<unsigned>(result.error_code);
        const QMap<unsigned,QString> errors={{1001,"参数错误"},{1002,"不支持的命令"},{1003,"不支持的灯型"},{1004,"执行失败"}};
        const auto reason=result.message.empty()?errors.value(code):QString::fromStdString(result.message);
        const auto text=QString("%1 · %2 · 错误码 %3 %4")
            .arg(bcm?"BCM":"Gateway").arg(success?"成功":"失败")
            .arg(code).arg(reason);
        lightStates_[pendingLight_]->setText(success && devices_.item(2,1)->text()=="ONLINE"?(pendingOn_?"开":"关"):"未知");
        controlOutput_->appendPlainText(QString("请求 %1 · %2").arg(pendingSeq_).arg(text));
        ingest(QString("Control TCP: src=%1 dst=External Client type=CONTROL_RESP seq=%2 result=%3")
               .arg(bcm?"BCM ECU":"Gateway").arg(pendingSeq_).arg(text));
        if(!bcm && devices_.item(2,1)->text()=="ONLINE" && (result.message=="BCM_UNAVAILABLE" || result.message=="BCM_UART_DISCONNECTED")){
            beats_[2].invalidate();
            setState(2,"未知");
        }
        pendingSeq_=0;
        replyTimer_.stop();
        updateControlButtons();
    }
}


// 从主题原值重算样式（输入：无；输出：无返回值，更新所有页面的字体与尺寸）
void Monitor::applyZoom(){
    percent_=zoom_->currentText().chopped(1).toInt();
    auto px=[this](int n){return qRound(n*percent_/100.);};
    const auto base=qApp->styleSheet();
    static const QRegularExpression units(R"((\d+)px)");
    auto matches=units.globalMatch(base);
    QString scaled;
    qsizetype start=0;
    while(matches.hasNext()){
        auto m=matches.next();
        scaled+=base.mid(start,m.capturedStart()-start)+QString::number(px(m.captured(1).toInt()))+"px";
        start=m.capturedEnd();
    }
    setStyleSheet(scaled+base.mid(start)+
        "QPushButton#primary:disabled{background:#202b39;color:#8799aa;}"
        "QComboBox{padding-right:"+QString::number(px(24))+"px;}");
    for(auto layout:findChildren<QLayout*>()){
        layout->setSpacing(px(8));
        if(layout->parentWidget() && layout->parentWidget()->layout()==layout)
            layout->setContentsMargins(px(10),px(10),px(10),px(10));
    }
    for(auto view:findChildren<QTableView*>()){
        view->verticalHeader()->setDefaultSectionSize(px(38));
        view->horizontalHeader()->setMinimumSectionSize(px(view==trafficView_?143:154));
        if(view!=trafficView_) view->setMaximumHeight(px(315));
        view->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);
        view->setMinimumHeight(px(view==trafficView_?175:220));
    }
    for(auto spin:findChildren<QAbstractSpinBox*>()) spin->setButtonSymbols(QAbstractSpinBox::PlusMinus);
    for(auto edit:findChildren<QPlainTextEdit*>()) edit->setMinimumHeight(px(92));
    rail_->setMaximumWidth(px(200));
    rail_->setMinimumWidth(px(185));
    reflow();
}

// 在当前窗口处理页面缩放（输入：事件对象和事件；输出：是否消费快捷键或滚轮）
bool Monitor::eventFilter(QObject* target,QEvent* event){
    auto widget=qobject_cast<QWidget*>(target);
    if(!widget || widget->window()!=this) return false;
    int step=0;
    if(event->type()==QEvent::KeyPress){
        auto key=static_cast<QKeyEvent*>(event);
        if(!key->modifiers().testFlag(Qt::ControlModifier)) return false;
        if(key->key()==Qt::Key_0){zoom_->setCurrentIndex(2);return true;}
        if(key->key()==Qt::Key_Plus || key->key()==Qt::Key_Equal) step=1;
        if(key->key()==Qt::Key_Minus) step=-1;
    }else if(event->type()==QEvent::Wheel){
        auto wheel=static_cast<QWheelEvent*>(event);
        if(wheel->modifiers().testFlag(Qt::ControlModifier) && wheel->angleDelta().y())
            step=wheel->angleDelta().y()>0?1:-1;
    }
    if(!step) return false;
    zoom_->setCurrentIndex(qBound(0,zoom_->currentIndex()+step,zoom_->count()-1));
    return true;
}

// 处理窗口尺寸变化（输入：尺寸事件；输出：无返回值，按可用宽度重新排版）
void Monitor::resizeEvent(QResizeEvent* event){
    QMainWindow::resizeEvent(event);
    reflow();
}

// 调整导航、卡片和筛选栏（输入：无；输出：无返回值，不重建设备模型）
void Monitor::reflow(){
    const int logical=width()*100/percent_;
    const bool narrow=logical<970;
    rail_->setVisible(!narrow);
    compact_->setVisible(narrow);
    findChild<QLabel*>("title")->setVisible(!narrow);
    const int available=logical-(narrow?0:215);
    preview_->setDirection(available<780?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight);
    filters_->setDirection(available<680?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight);
    const int count=available>=760?4:available>=390?2:1;
    if(columns_==count) return;
    columns_=count;
    for(auto group:groups_) cardsGrid_->removeWidget(group);
    for(int i=0;i<groups_.size();++i) cardsGrid_->addWidget(groups_[i],i/count,i%count);
}
