/*
该文件作用：维护 UART 帧解析状态和诊断计数，完成 CRC 校验、控制请求解码及出站帧封装。
*/

#include "uart_protocol.h"
#include "stm32f1xx_hal.h"

// UART协议帧头
#define UART_FRAME_HEAD_1 0xAA
#define UART_FRAME_HEAD_2 0x55

// UART业务段最小长度
#define UART_MIN_BODY_LEN 7

// UART业务段最大长度
#define UART_MAX_BODY_LEN 1024

// UART完整候选帧最大长度
#define UART_MAX_FRAME_LEN (UART_MAX_BODY_LEN + 6)

// UART接收空闲超时时间（ms）
#define UART_IDLE_TIMEOUT_MS 200

// UART报文解析状态
typedef enum
{
    WAIT_AA = 0,  // 等待第一个帧头字节
    WAIT_55,      // 等待第二个帧头字节
    READ_LEN_H,   // 读取长度高字节
    READ_LEN_L,   // 读取长度低字节
    READ_BODY,    // 读取业务数据
    READ_CRC_H,   // 读取CRC高字节
    READ_CRC_L    // 读取CRC低字节
} UartParserState;

// UART报文解析器数据结构
typedef struct
{
    UartParserState state;             // 当前解析状态
    uint8_t frame[UART_MAX_FRAME_LEN]; // 候选报文缓冲区
    uint16_t frame_len;                // 当前已缓存字节数
    uint16_t body_len;                 // 业务段长度
    uint16_t expected_len;             // 预期完整帧长度
    uint32_t start_tick;               // 候选帧开始时间
    uint32_t last_rx_tick;             // 最近一次接收数据时间
} UartParser;

// 初始化UART报文解析器
static UartParser uart_parser = {0};

// 完整候选帧接收次数（尚未进行CRC校验）
volatile uint32_t uart_rx_frame_count = 0;

// 非法长度错误次数
volatile uint32_t uart_rx_invalid_lengths = 0;

// 最近一次完整候选帧的长度
volatile uint16_t uart_rx_last_frame_len = 0;

// CRC校验成功次数
volatile uint32_t uart_rx_valid_frames = 0;

// CRC校验失败次数
volatile uint32_t uart_rx_crc_errors = 0;

// 最近一次计算得到的CRC
volatile uint16_t uart_rx_calculated_crc = 0;

// 最近一次报文携带的CRC
volatile uint16_t uart_rx_received_crc = 0;

// 接收超时次数
volatile uint32_t uart_rx_timeouts = 0;

// 计算CRC16/MODBUS（输入：数据地址、数据长度；输出：CRC校验值）
static uint16_t UART_CRC16(const uint8_t *data, uint16_t len)
{
    // CRC寄存器初始值
    uint16_t crc = 0xFFFF;

    // 依次处理每个字节
    for (uint16_t i = 0; i < len; i++)
    {
        // 将当前字节异或到CRC寄存器低8位
        crc ^= data[i];

        // 对当前字节执行8次移位运算
        for (uint8_t bit = 0; bit < 8; bit++)
        {
            // 判断CRC寄存器最低位是否为1
            if (crc & 0x0001)
            {
                crc = (crc >> 1) ^ 0xA001;
            }
            else
            {
                crc >>= 1;
            }
        }
    }

    return crc;
}

// 校验当前候选帧（输入：无；输出：1成功，0失败）
static uint8_t UART_Parser_CheckCRC(void)
{
    // 获取当前完整帧长度
    uint16_t len = uart_parser.frame_len;

    // 提取报文末尾的CRC，高字节在前
    uart_rx_received_crc =
        ((uint16_t)uart_parser.frame[len - 2] << 8) |
        uart_parser.frame[len - 1];

    // 计算LEN字段和完整业务段的CRC
    uart_rx_calculated_crc =
        UART_CRC16(&uart_parser.frame[2],
                   uart_parser.body_len + 2);

    // 比较计算结果与报文携带的CRC
    return uart_rx_calculated_crc == uart_rx_received_crc;
}

// 解码BCM控制请求（输入：请求结构体地址；输出：1成功，0失败）
static uint8_t UART_DecodeControlRequest(BcmControlRequest *request)
{
    // 控制请求的业务段长度固定为10字节
    if (uart_parser.body_len != 10)
    {
        return 0;
    }

    // 获取当前报文地址
    const uint8_t *frame = uart_parser.frame;

    // 检查源设备、目标设备和消息类型
    if (frame[4] != 0x05 ||
        frame[5] != 0x02 ||
        frame[6] != 0x02)
    {
        return 0;
    }

    // 提取设备ID
    request->src_id = frame[4];
    request->dst_id = frame[5];

    // 按大端序提取32位序列号
    request->seq =
        ((uint32_t)frame[7] << 24) |
        ((uint32_t)frame[8] << 16) |
        ((uint32_t)frame[9] << 8) |
        frame[10];

    // 提取控制请求载荷
    request->command = frame[11];
    request->light = frame[12];
    request->state = frame[13];

    // 检查序列号是否合法
    if (request->seq == 0)
    {
        return 0;
    }

    return 1;
}

// 复位UART解析器（输入：无；输出：无返回值，清除候选帧进度与计时）
static void UART_Parser_Reset(void)
{
    // 恢复到等待帧头状态
    uart_parser.state = WAIT_AA;

    // 清除当前报文的长度信息
    uart_parser.frame_len = 0;
    uart_parser.body_len = 0;
    uart_parser.expected_len = 0;

    // 清除当前报文的时间信息
    uart_parser.start_tick = 0;
    uart_parser.last_rx_tick = 0;
}

// 检查报文接收超时（输入：无；输出：无返回值，空闲超时时计数并复位）
void UART_Parser_CheckTimeout(void)
{
    // 当前没有正在接收的报文
    if (uart_parser.state == WAIT_AA)
    {
        return;
    }

    // 判断接收间隔是否达到200ms
    if ((uint32_t)(HAL_GetTick() - uart_parser.last_rx_tick)
        >= UART_IDLE_TIMEOUT_MS)
    {
        // 记录超时次数
        uart_rx_timeouts++;

        // 放弃当前报文，重新等待帧头
        UART_Parser_Reset();
    }
}

// 输入一个字节并在请求完整时调用处理函数（输入：接收字节、请求处理函数；输出：无返回值）
void UART_Parser_Feed(uint8_t data, UartControlRequestHandler on_request)
{
    // 根据当前状态处理接收到的字节
    switch (uart_parser.state)
    {
        case WAIT_AA:
        {
            // 检查第一个帧头字节
            if (data == UART_FRAME_HEAD_1)
            {
                uart_parser.frame[0] = data;
                uart_parser.frame_len = 1;

                // 记录候选帧开始时间
                uart_parser.start_tick = HAL_GetTick();
                uart_parser.last_rx_tick = uart_parser.start_tick;

                // 等待第二个帧头字节
                uart_parser.state = WAIT_55;
            }
            break;
        }

        case WAIT_55:
        {
            // 成功识别完整帧头
            if (data == UART_FRAME_HEAD_2)
            {
                uart_parser.frame[1] = data;
                uart_parser.frame_len = 2;
                uart_parser.last_rx_tick = HAL_GetTick();

                // 进入长度解析阶段
                uart_parser.state = READ_LEN_H;
            }
            // 当前字节可能是新的帧头起点
            else if (data == UART_FRAME_HEAD_1)
            {
                uart_parser.frame[0] = data;
                uart_parser.frame_len = 1;

                // 重新记录候选帧时间
                uart_parser.start_tick = HAL_GetTick();
                uart_parser.last_rx_tick = uart_parser.start_tick;
            }
            // 帧头匹配失败
            else
            {
                UART_Parser_Reset();
            }
            break;
        }

        case READ_LEN_H:
        {
            // 保存长度高字节
            uart_parser.frame[uart_parser.frame_len++] = data;

            // 将高字节移动至16位长度变量的高8位
            uart_parser.body_len = (uint16_t)data << 8;

            uart_parser.last_rx_tick = HAL_GetTick();
            uart_parser.state = READ_LEN_L;
            break;
        }

        case READ_LEN_L:
        {
            // 保存长度低字节
            uart_parser.frame[uart_parser.frame_len++] = data;

            // 合并长度高字节和低字节
            uart_parser.body_len |= data;

            // 检查业务段长度是否合法
            if (uart_parser.body_len < UART_MIN_BODY_LEN ||
                uart_parser.body_len > UART_MAX_BODY_LEN)
            {
                uart_rx_invalid_lengths++;
                UART_Parser_Reset();
                break;
            }

            // 计算预期完整帧长度
            uart_parser.expected_len = uart_parser.body_len + 6;

            uart_parser.last_rx_tick = HAL_GetTick();
            uart_parser.state = READ_BODY;
            break;
        }

        case READ_BODY:
        {
            // 保存业务段数据
            uart_parser.frame[uart_parser.frame_len++] = data;
            uart_parser.last_rx_tick = HAL_GetTick();

            // 判断业务段是否接收完成
            if (uart_parser.frame_len == uart_parser.body_len + 4)
            {
                uart_parser.state = READ_CRC_H;
            }
            break;
        }

        case READ_CRC_H:
        {
            // 保存CRC高字节
            uart_parser.frame[uart_parser.frame_len++] = data;

            uart_parser.last_rx_tick = HAL_GetTick();
            uart_parser.state = READ_CRC_L;
            break;
        }

        case READ_CRC_L:
        {
            // 保存CRC低字节
            uart_parser.frame[uart_parser.frame_len++] = data;

            // 记录完整候选帧接收情况
            uart_rx_frame_count++;
            uart_rx_last_frame_len = uart_parser.frame_len;

            // 对完整候选帧进行CRC校验
            if (UART_Parser_CheckCRC() == 1)
            {
                // CRC校验成功
                uart_rx_valid_frames++;

                // 保存解码后的控制请求
                BcmControlRequest request;

                // 解码成功后处理控制请求
                if (UART_DecodeControlRequest(&request) == 1)
                {
                    // 在复位候选前同步交付请求，保持原有处理顺序。
                    on_request(&request);
                }
            }
            else
            {
                // CRC校验失败
                uart_rx_crc_errors++;
            }

            // 完整候选处理后复位，下一字节重新搜索帧头
            UART_Parser_Reset();
            break;
        }

        default:
        {
            // 状态值异常时恢复到等待帧头
            UART_Parser_Reset();
            break;
        }
    }
}

// 封装 BCM 心跳（输入：序列号、心跳帧输出缓冲区；输出：无返回值，写入完整帧）
void UART_EncodeHeartbeat(uint32_t seq, uint8_t frame[UART_HEARTBEAT_FRAME_SIZE])
{
    // 填写帧头
    frame[0] = UART_FRAME_HEAD_1;
    frame[1] = UART_FRAME_HEAD_2;

    // 填写业务段长度
    frame[2] = 0x00;
    frame[3] = 0x07;

    // 填写源设备、目标设备和消息类型
    frame[4] = 0x02;
    frame[5] = 0x04;
    frame[6] = 0x04;

    // 按大端序填写心跳序列号
    frame[7]  = (uint8_t)(seq >> 24);
    frame[8]  = (uint8_t)(seq >> 16);
    frame[9]  = (uint8_t)(seq >> 8);
    frame[10] = (uint8_t)seq;

    // 计算CRC，覆盖LEN和业务段
    uint16_t crc = UART_CRC16(&frame[2], 9);

    // 按大端序填写CRC
    frame[11] = (uint8_t)(crc >> 8);
    frame[12] = (uint8_t)crc;
}

// 封装控制响应（输入：原请求、业务错误码、响应帧输出缓冲区；输出：无返回值，写入完整帧）
void UART_EncodeControlResponse(const BcmControlRequest *request, uint16_t error_code,
                                uint8_t frame[UART_CONTROL_RESPONSE_FRAME_SIZE])
{
    // 填写帧头
    frame[0] = UART_FRAME_HEAD_1;
    frame[1] = UART_FRAME_HEAD_2;

    // 填写LEN，业务段固定为11字节
    frame[2] = 0x00;
    frame[3] = 0x0B;

    // 响应报文交换源设备和目标设备
    frame[4] = request->dst_id;
    frame[5] = request->src_id;

    // 消息类型为CONTROL_RESP
    frame[6] = 0x03;

    // 复用原始请求的SEQ，按大端序写入
    frame[7]  = (uint8_t)(request->seq >> 24);
    frame[8]  = (uint8_t)(request->seq >> 16);
    frame[9]  = (uint8_t)(request->seq >> 8);
    frame[10] = (uint8_t)request->seq;

    // 填写执行结果
    frame[11] = error_code == 0 ? 0x00 : 0x01;

    // 按大端序填写错误码
    frame[12] = (uint8_t)(error_code >> 8);
    frame[13] = (uint8_t)error_code;

    // 暂时不携带提示信息
    frame[14] = 0x00;

    // 计算LEN字段及业务段的CRC
    uint16_t crc = UART_CRC16(&frame[2], 13);

    // 按大端序填写CRC
    frame[15] = (uint8_t)(crc >> 8);
    frame[16] = (uint8_t)crc;
}
