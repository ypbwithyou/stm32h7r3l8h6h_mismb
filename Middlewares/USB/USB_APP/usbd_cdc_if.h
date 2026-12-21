/**
 ****************************************************************************************************
 * @file        usbd_cdc_if.h
 * @author      正点原子团队(ALIENTEK)
 * @version     V1.0
 * @date        2024-05-21
 * @brief       USB CDC应用代码
 * @license     Copyright (c) 2020-2032, 广州市星翼电子科技有限公司
 ****************************************************************************************************
 * @attention
 * 
 * 实验平台:正点原子 H7R3开发板
 * 在线视频:www.yuanzige.com
 * 技术论坛:www.openedv.com
 * 公司网址:www.alientek.com
 * 购买地址:openedv.taobao.com
 * 
 ****************************************************************************************************
 */

#ifndef __USBD_CDC_IF_H
#define __USBD_CDC_IF_H

#include "usbd_cdc.h"
#include "slidingWindowReceiver_c.h"

/* 缓冲区大小定义 */
#define USBD_CDC_RX_BUF_SIZE        2000
#define USBD_CDC_PRINTF_BUF_SIZE    200
#define USBD_CDC_TX_TIMROUT         200 /* 大帧经桥传输可达 15~30ms+主机轮询延迟，10ms 必超时导致发送缓冲被覆盖（CRC 错误根因） */

/* 导出相关变量 */
extern USBD_CDC_ItfTypeDef USBD_CDC_fops;
extern uint16_t g_usbd_cdc_rx_sta;
extern uint16_t g_usbd_cdc_rx_len;
extern uint8_t g_usbd_cdc_rx_buffer[USBD_CDC_RX_BUF_SIZE];
extern SlidingWindowReceiver_C g_slidingWindow_receiver;

/* 函数声明 */
void usbd_cdc_transmit(uint8_t *data, uint32_t len);
void usbd_cdc_tx_wait(void); /* 等待上一帧 USB 传输完成（覆写共享发送缓冲前必须调用） */
uint8_t usbd_cdc_tx_busy(void); /* 1 = 上一帧仍在途，调用方应跳过本次数据发送避免阻塞 */
void usb_printf(char *fmt, ...);

#endif
