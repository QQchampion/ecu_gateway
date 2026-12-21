/* 该文件作用：启动编译时固定身份的可视化模拟 ECU，防止同类窗口重复注册。 */
#include "Theme.h"
#include "Ecu.h"

// 启动单个客户端（输入：命令行参数；输出：应用退出码，重复启动返回 1）
int main(int argc,char** argv){
    QApplication app(argc,argv);
    applyTheme(app);
    QLockFile lock(QDir::tempPath()+"/"+app.applicationName()+".lock");
    lock.setStaleLockTime(0);
    if(!lock.tryLock()){
        QMessageBox::warning(nullptr,"设备占用","同一 ECU 窗口已运行");
        return 1;
    }
    Ecu window(POWER_ROLE);
    window.show();
    return app.exec();
}
