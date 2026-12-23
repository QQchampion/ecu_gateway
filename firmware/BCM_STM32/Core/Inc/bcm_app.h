/*
该文件作用：提供 BCM 灯光控制请求处理与周期心跳任务入口。
*/

#ifndef BCM_APP_H
#define BCM_APP_H

#include "uart_protocol.h"

// 执行控制请求并发送响应（输入：已解码的控制请求；输出：无返回值，按执行结果回复）
void BCM_HandleControlRequest(const BcmControlRequest *request);

// 检查并执行周期心跳（输入：无；输出：无返回值，到期时尝试发送心跳）
void BCM_HeartbeatTask(void);

#endif
