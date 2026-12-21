/* 该文件作用：启动 Gateway 监控窗口并加载统一中文主题。 */
#include "Monitor.h"
#include "Theme.h"

// 运行监控台（输入：可选日志路径或测试参数；输出：窗口退出码）
int main(int argc,char** argv){
    QApplication app(argc,argv);
    applyTheme(app);
    Monitor window;
    if(app.arguments().contains("--smoke")) QTimer::singleShot(100,&app,&QApplication::quit);
    else if(argc==2) window.openLog(app.arguments().at(1));
    window.show();
    return app.exec();
}
