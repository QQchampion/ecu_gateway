/*
该文件作用：将 USART1 的 IDLE、HT 和 TC 事件给出的 DMA 新增字节送入软件 FIFO，供主循环读取。
*/

#include "uart_rx.h"
#include "usart.h"

// DMA接收缓冲区大小
#define UART_RX_DMA_SIZE 256

// 软件FIFO数组大小，实际容量为2047字节
#define UART_RX_FIFO_SIZE 2048

// UART接收FIFO数据结构
typedef struct
{
    uint8_t buffer[UART_RX_FIFO_SIZE]; // 数据存储数组
    volatile uint16_t head;           // 下一次写入位置
    volatile uint16_t tail;           // 下一次读取位置
    volatile uint32_t overflow_count; // 丢弃字节计数
} UartRxFifo;

// DMA循环接收缓冲区
uint8_t uart_rx_dma_buffer[UART_RX_DMA_SIZE];

// 上一次已处理到的DMA缓冲区位置
static uint16_t uart_rx_old_pos = 0;

// 接收事件回调次数
volatile uint32_t uart_rx_event_count = 0;

// 最近一次接收事件对应的缓冲区位置
volatile uint16_t uart_rx_event_pos = 0;

// 最近一次接收事件的类型
volatile HAL_UART_RxEventTypeTypeDef uart_rx_event_type;

// 初始化UART接收FIFO
static UartRxFifo uart_rx_fifo = {0};

// 启动 USART1 循环 DMA 接收（输入：无；输出：HAL 启动状态）
HAL_StatusTypeDef UART_RX_Start(void)
{
    return HAL_UARTEx_ReceiveToIdle_DMA(&huart1, uart_rx_dma_buffer, UART_RX_DMA_SIZE);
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

    // FIFO 由中断写入、主循环读取，屏障约束索引和数据的访问顺序
    __DMB();
    uart_rx_fifo.buffer[uart_rx_fifo.head] = data;

    // 确保数据写入完成后再发布head
    __DMB();
    uart_rx_fifo.head = next_head;

    return 1;
}

// 从FIFO读取一个字节（输入：输出变量地址；输出：1成功，0失败）
uint8_t UART_FIFO_Pop(uint8_t *data)
{
    // 判断FIFO是否为空
    if (uart_rx_fifo.head == uart_rx_fifo.tail)
    {
        return 0;
    }

    // 观察到写索引后，先通过屏障再读取对应数据
    __DMB();
    *data = uart_rx_fifo.buffer[uart_rx_fifo.tail];

    // 确保数据读取完成后再释放该位置
    __DMB();
    uart_rx_fifo.tail =
        (uart_rx_fifo.tail + 1) % UART_RX_FIFO_SIZE;

    return 1;
}

// 提取DMA新增数据并写入FIFO（输入：当前接收位置；输出：无返回值，新增字节写入 FIFO）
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

// 处理UART接收事件（输入：UART句柄、缓冲区位置；输出：无返回值，更新接收统计并提取新增字节）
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

        // IDLE、HT 和 TC 都提供同一 DMA 缓冲区的位置，由同一段逻辑提取新增字节。
        UART_RX_Extract(Size);
    }
}
