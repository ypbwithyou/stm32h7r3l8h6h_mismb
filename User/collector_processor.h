/******************************************************************************
  * This software can only be used for  production/manufacturing equipments.
  * Without permission, it cannot be copied and used in any form or provided to any
    third party.
  ------------------------------------------------------------------------
  文件名称：collector_processor.h
  文件标识：采集数据处理
  摘    要：
  当前版本：1.0
  作    者：
  创建日期：2025年12月25日
  修改记录：
*******************************************************************************/
#ifndef __COLLECTOR_PROCESSOR_H
#define __COLLECTOR_PROCESSOR_H

#include <stdint.h>
#include "app_common.h"
#include "./LIBS/lib_circular_buffer/CircularBuffer.h"

/* 配置参数 */
#define ADC_SAMPLE_RATE 10000   // 50KSPS
#define ADC_DATA_QUEUE_SIZE 256 // 数据队列大小

#define SPI_NUM 3                           // SPI总线数量
#define SPI_CH_NUM 8                        // 单SPI总线上ADC通道数（菊花链）
#define ADC_CH_TOTAL (SPI_NUM * SPI_CH_NUM) // 总逻辑通道数 = 24
#define ADC_DATA_LEN 2                      // 单个ADC数据字节数（uint16_t）
#define ADC_CH_ENABLED_MAX ADC_CH_TOTAL     // 最大使能通道数

/* ADC数据结构 */
/* 三路 SPI 统一走 DMA（不再按 25.6kHz 切 Polling）；保留该宏作为采样率上限校验 */
#define ADC_DMA_MAX_RATE 500000U
#define ADC_POLL_MAX_CHANNELS 3U

/* ---------------------------------------------------------------------------
 * 采集/传输预算（单位 ns，可按实测标定后调整）
 * 每帧必须满足：
 *   frame_ns(1e9/rate) >= ADC_FRAME_FIXED_NS + max_piece * ADC_SPI4_PIECE_NS
 * 且总数据率：
 *   2 * ch_cnt * rate <= ADC_USB_MAX_BPS
 *
 * ADC_FRAME_FIXED_NS：每帧 ISR 固定开销（不含 CONVST 与 SPI 移位），
 *   包含启动三路 DMA、轮询收尾、cache 维护、写 cb、进出中断。
 *   标定方法：临时把 gtim.h 的 ADC_DMA_STATS_DEBUG 置 1（仅小通道数测试），
 *   看 [AdcStat] 的 isrmax，或用调试器看 gtim_dma_stats_get().isr_max_cycles/600，
 *   再减去 max_piece*640ns 与 CONVST(1.5us)。默认 8900ns 为 3ch@102400 实测推算值。
 * ADC_SPI4_PIECE_NS：SPI4=25MHz 时每片 ADS8319(2 字节=16bit) 移位时间
 *   16bit / 25MHz = 640ns；SPI1/2=30MHz 为 533ns，取较慢的 640ns 保守计算。
 * ADC_USB_MAX_BPS：稳定传输上限。实测 USB 裸吞吐约 4.25MB/s，但 ISR 占用 CPU
 *   后主循环有效吞吐会下降，默认取 1.6MB/s（24ch@25600=1.23MB/s 可过，
 *   24ch@51200=2.46MB/s 拒绝）。按实测结果调大/调小即可。
 * ------------------------------------------------------------------------- */
#define ADC_FRAME_FIXED_NS 8900U
#define ADC_SPI4_PIECE_NS 640U
#define ADC_USB_MAX_BPS 1600000UL

typedef enum
{
    ADC_COLLECT_MODE_DMA = 0,
    ADC_COLLECT_MODE_POLLING = 1,
} AdcCollectMode;

typedef struct
{
  uint16_t data[ADC_CH_TOTAL]; // [spi*8+adc] = data
  uint32_t timestamp;
} ADC_Sample_t;

#define ADC_CB_SIZE_PER_CH (BLOCK_LEN * ADC_DATA_LEN * 16) // 每通道缓冲，建议4×BLOCK
extern CircularBuffer *g_cb_ch[ADC_CH_TOTAL];             // 24个独立通道缓冲区

/* 通道使能掩码（运行时由配置文件设置）*/
extern uint32_t g_ch_enable_mask; // bit-i: 通道i使能标志
extern uint8_t  g_enabled_chs[ADC_CH_TOTAL];  // 使能的通道号列表（有序）
extern uint8_t  g_enabled_ch_cnt;             // 使能通道总数
extern uint8_t g_spi_adc_cnt[SPI_NUM];  // 加在 g_ch_enable_mask 下面

extern volatile uint8_t g_adc_conv_ready;  // 改为计数器

extern volatile uint32_t g_cb_overflow_cnt;  // 缓冲区溢出次数

int8_t collect_cb_init_all(uint32_t cb_len_per_ch);
void collect_cb_free_all(void);

void AdcCbClear(void);

void AdcCollectorContrl(uint8_t run_status);
void CfgAdcSampleRate(uint32_t sample_rate);
uint32_t AdcCollectorMatchSampleRate(uint32_t requested_rate, uint8_t enabled_ch_cnt);
uint8_t AdcCollectorMaxChannelsForRate(uint32_t requested_rate);
AdcCollectMode AdcCollectorSelectMode(uint32_t sample_rate);
AdcCollectMode AdcCollectorGetMode(void);

void adc_write_spi_channels(uint8_t spi_idx, const uint16_t adc_data[SPI_CH_NUM],
                            uint32_t timestamp);

#endif // __COLLECTOR_PROCESSOR_H
