/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "dma.h"
#include "usart.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */


// ==================== UART缓冲区配置 ====================

// DMA接收缓冲区大小
#define UART_RX_DMA_SIZE 256

// 软件FIFO数组大小，实际容量为2047字节
#define UART_RX_FIFO_SIZE 2048

// ==================== UART协议配置 ====================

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

// UART候选帧最长等待时间（ms）
#define UART_FRAME_TIMEOUT_MS 500

// 心跳发送周期，单位ms
#define BCM_HEARTBEAT_INTERVAL_MS 1000

// ==================== 枚举类型定义 ====================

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

// ==================== 结构体类型定义 ====================

// UART接收FIFO数据结构
typedef struct
{
    uint8_t buffer[UART_RX_FIFO_SIZE]; // 数据存储数组
    volatile uint16_t head;           // 下一次写入位置
    volatile uint16_t tail;           // 下一次读取位置
    volatile uint32_t overflow_count; // 丢弃字节计数
} UartRxFifo;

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

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */


/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */

// ==================== DMA接收变量 ====================

// DMA循环接收缓冲区
uint8_t uart_rx_dma_buffer[UART_RX_DMA_SIZE];

// 上一次已处理到的DMA缓冲区位置
static uint16_t uart_rx_old_pos = 0;

// ==================== 接收事件调试变量 ====================

// 接收事件回调次数
volatile uint32_t uart_rx_event_count = 0;

// 最近一次接收事件对应的缓冲区位置
volatile uint16_t uart_rx_event_pos = 0;

// 最近一次接收事件的类型
volatile HAL_UART_RxEventTypeTypeDef uart_rx_event_type;

// ==================== FIFO实例 ====================

// 初始化UART接收FIFO
static UartRxFifo uart_rx_fifo = {0};

// ==================== 报文解析器实例 ====================

// 初始化UART报文解析器
static UartParser uart_parser = {0};

// 完整候选帧接收次数（尚未进行CRC校验）
volatile uint32_t uart_rx_frame_count = 0;

// 非法长度错误次数
volatile uint32_t uart_rx_invalid_lengths = 0;

// 最近一次完整候选帧的长度
volatile uint16_t uart_rx_last_frame_len = 0;

// ==================== CRC16/MODBUS 校验 ====================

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


/* USER CODE END PV */

/* USER CODE BEGIN PFP */

void SystemClock_Config(void);

// 从FIFO读取一个字节（输入：输出变量地址；输出：读取结果）
static uint8_t UART_FIFO_Pop(uint8_t *data);

// 向FIFO写入一个字节（输入：待写入字节；输出：写入结果）
static uint8_t UART_FIFO_Push(uint8_t data);

// 复位UART解析器（输入：无；输出：无）
static void UART_Parser_Reset(void);

// 向解析器输入一个字节（输入：接收到的字节；输出：无）
static void UART_Parser_Feed(uint8_t data);

// 计算CRC16/MODBUS（输入：数据地址、数据长度；输出：CRC校验值）
static uint16_t UART_CRC16(const uint8_t *data, uint16_t len);

// 校验当前候选帧（输入：无；输出：1成功，0失败）
static uint8_t UART_Parser_CheckCRC(void);

// 检查接收超时（输入：无；输出：无）
static void UART_Parser_CheckTimeout(void);

// ==================== 业务处理 ====================

// 解码BCM控制请求（输入：请求结构体地址；输出：1成功，0失败）
static uint8_t BCM_DecodeControlRequest(BcmControlRequest *request);

// 执行灯光控制（输入：控制请求地址；输出：1成功，0失败）
static uint16_t BCM_SetLight(const BcmControlRequest *request);

// 发送控制响应（输入：原始请求地址、错误码；输出：发送结果）
static HAL_StatusTypeDef BCM_SendControlResponse(
    const BcmControlRequest *request,
    uint16_t error_code);
		
		
// === 心跳处理 ===
		
// BCM心跳消息序列号
static uint32_t bcm_heartbeat_seq = 1;

// 上一次心跳发送时间
static uint32_t bcm_last_heartbeat_tick = 0;

// 发送BCM心跳（输入：无；输出：发送结果）
static HAL_StatusTypeDef BCM_SendHeartbeat(void);
		
// 检查并执行周期心跳（输入：无；输出：无）
static void BCM_HeartbeatTask(void);
		

/* USER CODE END PFP */

/* USER CODE BEGIN 0 */

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_DMA_Init();
  MX_USART1_UART_Init();
	
  /* USER CODE BEGIN 2 */ 
	
	// 启动支持IDLE事件通知的DMA接收
	if (HAL_UARTEx_ReceiveToIdle_DMA(&huart1, uart_rx_dma_buffer,
																	 UART_RX_DMA_SIZE) != HAL_OK)
	{
			Error_Handler();
	}

  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */
		
    /* USER CODE BEGIN 3 */
		
		// 保存从FIFO读取的字节
		uint8_t rx_byte;

		// 持续读取FIFO中的待处理数据
		while (UART_FIFO_Pop(&rx_byte) == 1)
		{
				// 将接收到的字节交给协议解析器
				UART_Parser_Feed(rx_byte);
		}

		// FIFO中的数据处理完毕后，检查接收超时
		UART_Parser_CheckTimeout();
		
		// 执行周期心跳任务
		BCM_HeartbeatTask();
				
	}
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.HSEPredivValue = RCC_HSE_PREDIV_DIV1;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLMUL = RCC_PLL_MUL9;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV2;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_2) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */

// 检查并执行周期心跳（输入：无；输出：无）
static void BCM_HeartbeatTask(void)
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

// 发送BCM心跳（输入：无；输出：发送结果）
static HAL_StatusTypeDef BCM_SendHeartbeat(void)
{
    // 心跳报文缓冲区
    uint8_t frame[13];

    // 填写帧头
    frame[0] = 0xAA;
    frame[1] = 0x55;

    // 填写业务段长度
    frame[2] = 0x00;
    frame[3] = 0x07;

    // 填写源设备、目标设备和消息类型
    frame[4] = 0x02;
    frame[5] = 0x04;
    frame[6] = 0x04;

    // 按大端序填写心跳序列号
    frame[7]  = (uint8_t)(bcm_heartbeat_seq >> 24);
    frame[8]  = (uint8_t)(bcm_heartbeat_seq >> 16);
    frame[9]  = (uint8_t)(bcm_heartbeat_seq >> 8);
    frame[10] = (uint8_t)bcm_heartbeat_seq;

    // 计算CRC，覆盖LEN和业务段
    uint16_t crc = UART_CRC16(&frame[2], 9);

    // 按大端序填写CRC
    frame[11] = (uint8_t)(crc >> 8);
    frame[12] = (uint8_t)crc;

    // 发送心跳报文
    HAL_StatusTypeDef result =
        HAL_UART_Transmit(&huart1, frame, sizeof(frame), 100);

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

// 解码BCM控制请求（输入：请求结构体地址；输出：1成功，0失败）
static uint8_t BCM_DecodeControlRequest(BcmControlRequest *request)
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



// 发送控制响应（输入：原始请求地址、错误码；输出：发送结果）
static HAL_StatusTypeDef BCM_SendControlResponse(
    const BcmControlRequest *request,
    uint16_t error_code)
{
    // 响应报文缓冲区
    uint8_t frame[17];

    // 填写帧头
    frame[0] = 0xAA;
    frame[1] = 0x55;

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

    // 通过USART1发送完整响应报文
    return HAL_UART_Transmit(&huart1, frame, sizeof(frame), 100);
}


// 复位UART解析器（输入：无；输出：无）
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


// 检查报文接收超时（输入：无；输出：无）
static void UART_Parser_CheckTimeout(void)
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

// 向解析器输入一个字节（输入：接收到的字节；输出：无）
static void UART_Parser_Feed(uint8_t data)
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
								if (BCM_DecodeControlRequest(&request) == 1)
								{
										// 执行灯光控制并获取错误码
										uint16_t error_code = BCM_SetLight(&request);

										// 向请求发送方返回执行结果
										BCM_SendControlResponse(&request, error_code);
								}

						}
						else
						{
								// CRC校验失败
								uart_rx_crc_errors++;
						}

						// 暂时直接复位，后续加入异常重扫机制
						UART_Parser_Reset();
						break;
				}

        default:
        {
            // 其他状态将在后续阶段实现
            UART_Parser_Reset();
            break;
        }
    }
}

// 向FIFO写入一个字节（输入：待写入字节；输出：1成功，0失败）
static uint8_t UART_FIFO_Push(uint8_t data)
{
    // 计算下一次写入位置
    uint16_t next_head =
        (uart_rx_fifo.head + 1) % UART_RX_FIFO_SIZE;

    // 判断FIFO是否已满
    if (next_head == uart_rx_fifo.tail)
    {
        uart_rx_fifo.overflow_count++;
        return 0;
    }

    // 确保确认可用空间后再写入数据
    __DMB();
    uart_rx_fifo.buffer[uart_rx_fifo.head] = data;

    // 确保数据写入完成后再发布head
    __DMB();
    uart_rx_fifo.head = next_head;

    return 1;
}

// 从FIFO读取一个字节（输入：输出变量地址；输出：1成功，0失败）
static uint8_t UART_FIFO_Pop(uint8_t *data)
{
    // 判断FIFO是否为空
    if (uart_rx_fifo.head == uart_rx_fifo.tail)
    {
        return 0;
    }

    // 确保确认数据可用后再读取
    __DMB();
    *data = uart_rx_fifo.buffer[uart_rx_fifo.tail];

    // 确保数据读取完成后再释放该位置
    __DMB();
    uart_rx_fifo.tail =
        (uart_rx_fifo.tail + 1) % UART_RX_FIFO_SIZE;

    return 1;
}

// 提取DMA新增数据并写入FIFO（输入：当前接收位置；输出：无）
static void UART_RX_Extract(uint16_t Size)
{
    // 检查接收位置是否合法
    if (Size > UART_RX_DMA_SIZE)
    {
        return;
    }

    // 位置相同，不重复提取数据
    if (Size == uart_rx_old_pos)
    {
        return;
    }

    // 情况一：未发生循环回绕
    if (Size > uart_rx_old_pos)
    {
        for (uint16_t i = uart_rx_old_pos; i < Size; i++)
        {
            UART_FIFO_Push(uart_rx_dma_buffer[i]);
        }
    }
    // 情况二：发生循环回绕
    else
    {
        // 先提取缓冲区尾部数据
        for (uint16_t i = uart_rx_old_pos; i < UART_RX_DMA_SIZE; i++)
        {
            UART_FIFO_Push(uart_rx_dma_buffer[i]);
        }

        // 再提取缓冲区头部数据
        for (uint16_t i = 0; i < Size; i++)
        {
            UART_FIFO_Push(uart_rx_dma_buffer[i]);
        }
    }

    // 更新已处理位置，避免重复提取
    uart_rx_old_pos = Size;
}

// 处理UART接收事件（输入：UART句柄、缓冲区位置；输出：无）
void HAL_UARTEx_RxEventCallback(UART_HandleTypeDef *huart,
                               uint16_t Size)
{
    // 确认事件来自USART1
    if (huart->Instance == USART1)
    {
        // 记录接收事件次数
        uart_rx_event_count++;

        // 记录DMA缓冲区当前位置
        uart_rx_event_pos = Size;

        // 获取本次接收事件的类型
        uart_rx_event_type = HAL_UARTEx_GetRxEventType(huart);
			
				// 提取DMA新增数据并写入FIFO
				UART_RX_Extract(Size);
    }
		
}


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

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
