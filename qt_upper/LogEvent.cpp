/* 该文件作用：按当前 Gateway 的日志格式提取消息，保留接收、路由提示和失败的区别。 */
#include "LogEvent.h"
#include <QRegularExpression>
#include <QStringList>

// 解析日志（输入：完整一行；输出：可信字段，未知行保留为诊断记录）
LogEvent parseLog(const QString& line){
    LogEvent e;
    e.channel="Gateway"; e.type="诊断"; e.result="记录";
    static const QRegularExpression uart("^UART received: src=(.+?) dst=(.+?) type=(\\d+) seq=(\\d+)$");
    static const QRegularExpression state("^State: (.+?) \\S+ -> (ONLINE|DEGRADED|OFFLINE)$");
    static const QRegularExpression control(R"(^Control TCP: src=(.+?) dst=(.+?) type=(CONTROL_REQ|CONTROL_RESP) seq=(\d+) result=(.*)$)");
    auto m=control.match(line);
    if(m.hasMatch()){
        e.channel="TCP"; e.source=m.captured(1); e.target=m.captured(2);
        e.type=m.captured(3); e.seq=m.captured(4); e.result=m.captured(5);
        return e;
    }
    m=uart.match(line);
    if(m.hasMatch()){
        e.channel="UART"; e.source=m.captured(1); e.target=m.captured(2);
        e.type=QStringList{"","STATUS","CONTROL_REQ","CONTROL_RESP","HEARTBEAT"}.value(m.captured(3).toInt(),"未知");
        e.seq=m.captured(4); e.result="已解码";
        // 设备表只用有效方向的 BCM 心跳更新时间。
        e.heartbeat=e.type=="HEARTBEAT" && e.source=="BCM ECU" && e.target=="Gateway";
    }else if((m=state.match(line)).hasMatch()){
        e.source=m.captured(1); e.channel=e.source=="BCM ECU" ? "UART" : "TCP"; e.type="状态"; e.state=m.captured(2); e.result=e.state;
    }else if(line.startsWith("Registered: ") || line.startsWith("Heartbeat: ")){
        e.channel="TCP"; e.source=line.section(": ",1); e.target="Gateway";
        e.type="HEARTBEAT"; e.heartbeat=true; e.result="已接收";
        if(line.startsWith("Registered:")) e.state="ONLINE";
    }else if(line.startsWith("Disconnected: ")){
        e.channel="TCP"; e.source=line.section(": ",1).trimmed(); e.type="状态"; e.state="OFFLINE"; e.result="已断开";
    }else if(line.startsWith("Gateway listening on ")){
        e.source="Gateway"; e.type="监听"; e.state="已启动监听"; e.result=e.state;
    }else if(line.startsWith("STATUS: ")){
        e.channel="TCP"; e.source="Power ECU"; e.target="Cluster ECU"; e.type="STATUS"; e.result="已解析";
    }else if(line.startsWith("Route target: ") || line.startsWith("route target ")){
        e.channel="TCP"; e.target=line.section(": ",1); e.type="路由";
        e.result=line.startsWith("Route")?"目标检查":line.contains("send failed")?"发送失败":"目标不可用";
    }else if(line.startsWith("UART ")){
        e.channel="UART";
        e.result="串口记录";
        // 串口断开时先使旧灯态失效，后续重新打开仍须等待有效心跳。
        if(line.startsWith("UART disconnected")){
            e.source="BCM ECU";
            e.type="状态";
            e.state="OFFLINE";
            e.result="链路断开";
        }
    }
    return e;
}
