/*
该文件作用：执行 BCM 灯光控制、发送控制响应，并管理周期心跳的计时与序列号。
*/

#include "bcm_app.h"
#include "main.h"
#include "usart.h"

// 心跳发送周期，单位ms
#define BCM_HEARTBEAT_INTERVAL_MS 1000

// 阻塞发送的 HAL 超时，单位为毫秒。
#define BCM_TX_TIMEOUT_MS 100U

// BCM心跳消息序列号
static uint32_t bcm_heartbeat_seq = 1;

// 上一次心跳发送时间
static uint32_t bcm_last_heartbeat_tick = 0;

// 执行灯光控制（输入：控制请求地址；输出：业务错误码）
static uint16_t BCM_SetLight(const BcmControlRequest *request)
{
    // 检查控制命令
    if (request->command != 0x01)
    {
        return 1002;
    }

    // 检查灯光状态
    if (request->state > 1)
    {
        return 1001;
    }

    // 保存待控制的GPIO引脚
    uint16_t pin;

    // 根据灯光类型选择LED
    switch (request->light)
    {
        case 0x01:
            pin = LED_RED_Pin;
            break;

        case 0x02:
            pin = LED_GREEN_Pin;
            break;

        case 0x03:
            pin = LED_BLUE_Pin;
            break;

        default:
            return 1003;
    }

    // 执行灯光控制，低电平点亮
    HAL_GPIO_WritePin(GPIOB, pin,
        request->state == 1 ? GPIO_PIN_RESET : GPIO_PIN_SET);

    // 返回执行成功
    return 0;
}

// 发送控制响应（输入：原请求地址、业务错误码；输出：HAL 发送状态）
static HAL_StatusTypeDef BCM_SendControlResponse(const BcmControlRequest *request,
                                                  uint16_t error_code)
{
    uint8_t frame[UART_CONTROL_RESPONSE_FRAME_SIZE];
    UART_EncodeControlResponse(request, error_code, frame);
    return HAL_UART_Transmit(&huart1, frame, sizeof(frame), BCM_TX_TIMEOUT_MS);
}

// 执行控制请求并发送响应（输入：已解码的控制请求；输出：无返回值，按执行结果回复）
void BCM_HandleControlRequest(const BcmControlRequest *request)
{
    uint16_t error_code = BCM_SetLight(request);
    BCM_SendControlResponse(request, error_code);
}

// 发送BCM心跳（输入：无；输出：发送结果）
static HAL_StatusTypeDef BCM_SendHeartbeat(void)
{
    uint8_t frame[UART_HEARTBEAT_FRAME_SIZE];
    UART_EncodeHeartbeat(bcm_heartbeat_seq, frame);

    // 发送心跳报文
    HAL_StatusTypeDef result =
        HAL_UART_Transmit(&huart1, frame, sizeof(frame), BCM_TX_TIMEOUT_MS);

    // 发送成功后递增序列号
    if (result == HAL_OK)
    {
        bcm_heartbeat_seq++;

        // 序列号回绕时跳过无效值0
        if (bcm_heartbeat_seq == 0)
        {
            bcm_heartbeat_seq = 1;
        }
    }

    return result;
}

// 检查并执行周期心跳（输入：无；输出：无返回值，到期时尝试发送心跳）
void BCM_HeartbeatTask(void)
{
    // 获取当前系统时间
    uint32_t now = HAL_GetTick();

    // 判断是否达到心跳发送周期
    if ((uint32_t)(now - bcm_last_heartbeat_tick)
        >= BCM_HEARTBEAT_INTERVAL_MS)
    {
        // 更新心跳发送时间
        bcm_last_heartbeat_tick = now;

        // 发送心跳报文
        BCM_SendHeartbeat();
    }
}
