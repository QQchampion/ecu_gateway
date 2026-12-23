/*
该文件作用：定义已解码的控制请求、逐字节解析接口及发送帧封装接口。
*/

#ifndef UART_PROTOCOL_H
#define UART_PROTOCOL_H

#include <stdint.h>

#define UART_HEARTBEAT_FRAME_SIZE 13U
#define UART_CONTROL_RESPONSE_FRAME_SIZE 17U

// BCM灯光控制请求
typedef struct
{
    uint8_t src_id;   // 源设备ID
    uint8_t dst_id;   // 目标设备ID
    uint32_t seq;     // 消息序列号
    uint8_t command;  // 控制命令
    uint8_t light;    // 灯光类型
    uint8_t state;    // 灯光状态
} BcmControlRequest;

// 在主循环中同步处理已通过 CRC 和请求头检查的控制请求，指针只在本次回调内有效。
typedef void (*UartControlRequestHandler)(const BcmControlRequest *request);

// 输入一个字节并在请求完整时调用处理函数（输入：接收字节、有效的请求处理函数；输出：无返回值）
void UART_Parser_Feed(uint8_t data, UartControlRequestHandler on_request);

// 检查接收是否空闲超时（输入：无；输出：无返回值，超时时复位解析状态并计数）
void UART_Parser_CheckTimeout(void);

// 封装 BCM 心跳（输入：序列号、心跳帧输出缓冲区；输出：无返回值，写入完整帧）
void UART_EncodeHeartbeat(uint32_t seq, uint8_t frame[UART_HEARTBEAT_FRAME_SIZE]);

// 封装控制响应（输入：原请求、业务错误码、响应帧输出缓冲区；输出：无返回值，写入完整帧）
void UART_EncodeControlResponse(const BcmControlRequest *request, uint16_t error_code,
                                uint8_t frame[UART_CONTROL_RESPONSE_FRAME_SIZE]);

#endif
