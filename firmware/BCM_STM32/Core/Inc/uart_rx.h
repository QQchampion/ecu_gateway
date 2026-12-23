/*
该文件作用：提供 USART1 循环 DMA 接收启动和接收 FIFO 读取接口。
*/

#ifndef UART_RX_H
#define UART_RX_H

#include "stm32f1xx_hal.h"

// 启动 USART1 循环 DMA 接收（输入：无；输出：HAL 启动状态）
HAL_StatusTypeDef UART_RX_Start(void);

// 从接收 FIFO 取一个字节（输入：字节输出地址；输出：读到字节返回 1，FIFO 为空返回 0）
uint8_t UART_FIFO_Pop(uint8_t *data);

#endif
