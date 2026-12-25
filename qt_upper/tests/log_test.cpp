/* 该文件作用：验证真实 Gateway 日志解析，重点防止把路由尝试和 UART 心跳误报为成功或在线。 */
#include "../LogEvent.h"

// 核对代表性日志（输入：无；输出：零表示所有断言通过）
int main(){
    auto e=parseLog("UART received: src=BCM ECU dst=Gateway type=4 seq=42");
    if(!e.heartbeat || !e.state.isEmpty() || e.seq!="42" || e.source!="BCM ECU" || e.target!="Gateway") return 1;
    if(parseLog("Registered: Cluster ECU").state!="ONLINE") return 2;
    if(parseLog("State: Power ECU ONLINE -> DEGRADED").state!="DEGRADED") return 3;
    if(parseLog("Disconnected: Power ECU").source!="Power ECU") return 4;
    if(parseLog("Route target: Cluster ECU").result!="目标检查") return 5;
    if(parseLog("route target send failed: Cluster ECU").result!="发送失败") return 6;
    if(!parseLog("STATUS: speed_kmh=60").seq.isEmpty()) return 7;
    if(parseLog("Disconnected: Cluster ECU  ").source!="Cluster ECU") return 8;
    if(parseLog("UART disconnected: Input/output error").state!="OFFLINE") return 9;
    if(!parseLog("UART listening on /dev/ttyUSB0").state.isEmpty()) return 10;
    return 0;
}
