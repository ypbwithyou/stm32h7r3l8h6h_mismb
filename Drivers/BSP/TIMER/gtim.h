#ifndef __GTIM_H
#define __GTIM_H

#include "./SYSTEM/sys/sys.h"

/* 通用定时器定义 */
#define GTIM_TIMX TIM2
#define GTIM_TIMX_IRQn TIM2_IRQn
#define GTIM_TIMX_IRQHandler TIM2_IRQHandler
#define GTIM_TIMX_CLK_ENABLE()       \
    do                               \
    {                                \
        __HAL_RCC_TIM2_CLK_ENABLE(); \
    } while (0)

/* 滴答定时器 */
#define TICKS_TIMX TIM3
#define TICKS_TIMX_CLK_ENABLE()      \
    do                               \
    {                                \
        __HAL_RCC_TIM3_CLK_ENABLE(); \
    } while (0)
// 滴答定时器配置参数
#define TICKS_TIMX_CLOCK_FREQ 300000000 // 300MHz
#define TICKS_TIMX_PRESCALER 300        // 不分频
#define TICKS_TIMX_PERIOD 0xFFFFFFFF    // 最大计数值

/* 采集链路诊断统计（供主循环每秒打印，定位 102.4k 掉点来源） */
typedef struct
{
    uint32_t tick;           /* TIM2 更新中断次数（理论值 = 采样率） */
    uint32_t overrun;        /* 上一帧未完成又到节拍，被跳过的帧数 */
    uint32_t finish;         /* 成功完成并写入 cb 的帧数 */
    uint32_t abort;          /* 超时/错误中止的帧数 */
    uint32_t start_fail;     /* DMA 启动失败次数 */
    uint32_t fail_streak;    /* 连续失败计数 */
    uint32_t cplt[3];        /* 各 SPI 的 DMA 完成次数 */
    uint32_t start_ok[3];    /* 各 SPI 的 DMA 启动成功次数 */
    uint32_t err[3];         /* 各 SPI 的错误回调次数 */
    uint32_t overload;       /* ISR 耗时接近帧周期、触发主动跳帧的次数 */
    uint32_t skip;           /* 为让出 CPU 给主循环而跳过的帧数 */
    uint32_t isr_max_cycles; /* 单帧 ISR 实测最大耗时（600MHz 周期数），用于标定帧预算 */
} gtim_dma_stats_t;

void gtim_dma_stats_get(gtim_dma_stats_t *out);
uint8_t gtim_dma_path_enabled(void);
uint16_t gtim_dma_fail_streak_get(void);

/* 连续 DMA 失败达到该值：ISR 停止后续节拍，主循环检测后自动停止采集，避免卡死 */
#define GTIM_DMA_MAX_FAIL_STREAK 8U

/* 置 1 时主循环每秒打印一行 [AdcStat] 诊断统计（会往 USB 数据流插文本，正式使用请保持 0） */
#define ADC_DMA_STATS_DEBUG 0

/* 函数声明 */
void gtim_timx_int_init(unsigned short arr, unsigned short psc);

void gtim_timx_cfg(uint16_t arr, uint16_t psc);
void gtim_timx_start(void);
void gtim_timx_stop(void);
void ticks_timx_start(void);
uint32_t ticks_timx_get_counter(void);
void ticks_timx_reset_counter(void);

#endif
