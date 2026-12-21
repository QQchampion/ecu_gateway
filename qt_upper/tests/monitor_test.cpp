/* 该文件作用：通过临时日志验证文件跟读、半行处理、设备状态和真实模式的灯控限制。 */
#include "../Monitor.h"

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
    bool disabled=false;
    for(auto button:window.findChildren<QPushButton*>()){
        if(button->text()=="模拟灯光控制") disabled=!button->isEnabled();
        if(button->text()=="清空显示") button->click();
    }
    if(!disabled || traffic->model()->rowCount()!=0 || log.size()==0) return 5;
    return 0;
}
