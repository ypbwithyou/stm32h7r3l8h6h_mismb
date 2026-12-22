#include "./BSP/TIMER/gtim.h"
#include "./BSP/LED/led.h"
#include "./BSP/ADS8319/ads8319.h"
#include "./BSP/SPI/spi.h"
#include "collector_processor.h"

#include <string.h>

/* 帧内轮询 DMA 完成的最大循环次数（每圈 ~5 个 CPU 周期，4000 圈 ≈ 33µs @600MHz，
 * 仅作异常兜底；正常最慢一路 24ch SPI4 = 16B@25MHz ≈ 5.1µs） */
#define GTIM_DMA_POLL_LOOPS 4000U
/* 过载保护：单帧 ISR 耗时 >= 帧周期记为过载，连续 4 帧过载则主动跳过 1 帧，
 * 把完整帧周期让给主循环，避免 ISR 连续占满 CPU 导致主循环饿死（表现为固件卡死）。 */
#define GTIM_ISR_OVERLOAD_STREAK 4U

TIM_HandleTypeDef g_gtimx_handle = {0};
TIM_HandleTypeDef g_timx_ticks_handle = {0};

volatile uint32_t g_gtim_it_counts = 0;
volatile uint32_t g_isr_overrun_count = 0;
static volatile uint8_t g_dma_busy = 0U;
static volatile uint8_t g_dma_pending_mask = 0U;
static volatile uint8_t g_dma_done_mask = 0U;
static volatile uint16_t g_dma_fail_streak = 0U;
static volatile uint32_t g_dma_start_ok_count[SPI_NUM] = {0U};
static volatile uint32_t g_dma_cplt_count[SPI_NUM] = {0U};
static volatile uint32_t g_dma_error_count[SPI_NUM] = {0U};
static volatile uint32_t g_dma_abort_count = 0U;
static volatile uint32_t g_dma_finish_count = 0U;
static volatile uint32_t g_dma_start_fail_count = 0U;
static volatile uint8_t g_last_start_fail_spi = 0xFFU;
static volatile uint8_t g_last_error_spi = 0xFFU;
static volatile uint8_t g_last_abort_pending_mask = 0U;
static volatile uint8_t g_last_abort_done_mask = 0U;
static uint16_t g_adc_buf[SPI_NUM][SPI_CH_NUM];
static uint8_t g_write_spi[ADC_CH_TOTAL];
static uint8_t g_write_pos[ADC_CH_TOTAL];
static uint8_t g_write_ch[ADC_CH_TOTAL];
static uint8_t g_write_cnt = 0U;
static uint32_t g_map_cached_mask = 0xFFFFFFFFUL;
static uint8_t g_map_cached_spi_cnt[SPI_NUM] = {0xFFU, 0xFFU, 0xFFU};
/* 帧周期对应的 CPU 周期数（TIM2=300MHz、CPU=600MHz，故乘 2），用于 ISR 过载判定 */
static uint32_t s_isr_frame_cycles = 0U;
static uint8_t s_isr_overload_streak = 0U;
static uint8_t s_isr_skip_next = 0U;
static volatile uint32_t g_isr_overload_count = 0U;
static volatile uint32_t g_isr_skip_count = 0U;
/* 单帧 ISR 实测最大耗时（CPU 周期），供主循环打印/调试器标定帧预算 */
static volatile uint32_t s_isr_max_cycles = 0U;

static void gtim_rebuild_write_map_if_needed(void);
static uint8_t gtim_dma_size_bytes(uint8_t spi_idx);
static void gtim_finish_frame_from_isr(void);
static void gtim_abort_frame_from_isr(void);
static void gtim_copy_rx_to_adc_buf(uint8_t spi_idx);
static void gtim_invalidate_spi_rx_cache(uint8_t spi_idx, uint8_t bytes);
static void gtim_collect_frame_polling(void);
static void gtim_dma_frame_from_isr(void);
static uint32_t gtim_calc_frame_cycles(uint16_t arr, uint16_t psc);

static void gtim_rebuild_write_map_if_needed(void)
{
    if ((g_map_cached_mask == g_ch_enable_mask) &&
        (memcmp(g_map_cached_spi_cnt, g_spi_adc_cnt, sizeof(g_map_cached_spi_cnt)) == 0))
    {
        return;
    }

    g_write_cnt = 0U;
    for (uint8_t spi = 0U; spi < SPI_NUM; spi++)
    {
        for (uint8_t pos = 0U; pos < g_spi_adc_cnt[spi]; pos++)
        {
            uint8_t ch = (uint8_t)(pos * SPI_NUM + spi);
            if (ch >= ADC_CH_TOTAL)
            {
                continue;
            }
            if ((g_ch_enable_mask & (1UL << ch)) == 0U)
            {
                continue;
            }
            g_write_spi[g_write_cnt] = spi;
            g_write_pos[g_write_cnt] = pos;
            g_write_ch[g_write_cnt] = ch;
            g_write_cnt++;
        }
    }

    g_map_cached_mask = g_ch_enable_mask;
    memcpy(g_map_cached_spi_cnt, g_spi_adc_cnt, sizeof(g_map_cached_spi_cnt));
}

static uint8_t gtim_dma_size_bytes(uint8_t spi_idx)
{
    return (uint8_t)((g_spi_adc_cnt[spi_idx] * ADS8319_DATA_BITS + 7U) / 8U);
}

static void gtim_invalidate_spi_rx_cache(uint8_t spi_idx, uint8_t bytes)
{
    uintptr_t start;
    uintptr_t end;

    if ((spi_idx >= SPI_NUM) || (bytes == 0U))
    {
        return;
    }

    start = ((uintptr_t)&spi_rx_buffer[spi_idx][0]) & ~((uintptr_t)31U);
    end = (((uintptr_t)&spi_rx_buffer[spi_idx][0]) + bytes + 31U) & ~((uintptr_t)31U);
    SCB_InvalidateDCache_by_Addr((uint32_t *)start, (int32_t)(end - start));
}

static void gtim_copy_rx_to_adc_buf(uint8_t spi_idx)
{
    uint8_t adc_cnt = g_spi_adc_cnt[spi_idx];

    for (uint8_t i = 0U; i < adc_cnt; i++)
    {
        g_adc_buf[spi_idx][i] = (uint16_t)(((uint16_t)spi_rx_buffer[spi_idx][2U * i] << 8) |
                                           spi_rx_buffer[spi_idx][2U * i + 1U]);
    }
}

static void gtim_collect_frame_polling(void)
{
    ADS8319_CONVST_HIGH();
    ads8319_delay_ns(ADS8319_T_CONV_NS);

    for (uint8_t spi = 0U; spi < SPI_NUM; spi++)
    {
        if (g_spi_adc_cnt[spi] == 0U)
        {
            continue;
        }

        ads8319_read_daisy_chain_fast((unsigned int)(spi + 1U), g_spi_adc_cnt[spi], g_adc_buf[spi]);
        g_dma_cplt_count[spi]++;
    }
 
    ADS8319_CONVST_LOW();

    for (uint8_t i = 0U; i < g_write_cnt; i++)
    {
        uint8_t spi = g_write_spi[i];
        uint8_t pos = g_write_pos[i];
        uint8_t ch = g_write_ch[i];
        (void)cb_write_u16(g_cb_ch[ch], g_adc_buf[spi][pos]);
    }
}

static uint32_t gtim_calc_frame_cycles(uint16_t arr, uint16_t psc)
{
    uint64_t cycles = (uint64_t)((uint32_t)arr + 1U) * ((uint32_t)psc + 1U) * 2U; /* TIM2 300MHz, CPU 600MHz */

    if (cycles > 0xFFFFFFFFULL)
    {
        cycles = 0xFFFFFFFFULL;
    }
    return (uint32_t)cycles;
}

static void gtim_finish_frame_from_isr(void)
{
    ads8319_stop_transfer();

    for (uint8_t i = 0U; i < g_write_cnt; i++)
    {
        uint8_t spi = g_write_spi[i];
        uint8_t pos = g_write_pos[i];
        uint8_t ch = g_write_ch[i];
        (void)cb_write_u16(g_cb_ch[ch], g_adc_buf[spi][pos]);
    }

    g_dma_finish_count++;
    /* 先清帧状态，最后再清 busy：TIM2 ISR 优先级更高，
     * 若 busy 先清零，新帧状态会被本 ISR 随后清掉，导致帧永远不完成。 */
    g_dma_pending_mask = 0U;
    g_dma_done_mask = 0U;
    g_dma_fail_streak = 0U;
    __DMB();
    g_dma_busy = 0U;
}

static void gtim_abort_frame_from_isr(void)
{
    g_last_abort_pending_mask = g_dma_pending_mask;
    g_last_abort_done_mask = g_dma_done_mask;

    for (uint8_t spi = 0U; spi < SPI_NUM; spi++)
    {
        if ((g_dma_pending_mask & (1U << spi)) != 0U)
        {
            spi_dma_stop((unsigned int)(spi + 1U));
        }
    }

    ads8319_stop_transfer();
    g_dma_abort_count++;
    g_dma_fail_streak++;
    g_dma_pending_mask = 0U;
    g_dma_done_mask = 0U;
    __DMB();
    g_dma_busy = 0U;
}

void gtim_dma_stats_get(gtim_dma_stats_t *out)
{
    if (out == NULL)
    {
        return;
    }
    out->tick = g_gtim_it_counts;
    out->overrun = g_isr_overrun_count;
    out->finish = g_dma_finish_count;
    out->abort = g_dma_abort_count;
    out->start_fail = g_dma_start_fail_count;
    out->fail_streak = g_dma_fail_streak;
    for (uint8_t i = 0U; i < SPI_NUM; i++)
    {
        out->cplt[i] = g_dma_cplt_count[i];
        out->start_ok[i] = g_dma_start_ok_count[i];
        out->err[i] = g_dma_error_count[i];
    }
    out->overload = g_isr_overload_count;
    out->skip = g_isr_skip_count;
    out->isr_max_cycles = s_isr_max_cycles;
}

uint8_t gtim_dma_path_enabled(void)
{
    return (AdcCollectorGetMode() == ADC_COLLECT_MODE_DMA) ? 1U : 0U;
}

uint16_t gtim_dma_fail_streak_get(void)
{
    return g_dma_fail_streak;
}

void gtim_timx_int_init(unsigned short arr, unsigned short psc)
{
    HAL_TIM_Base_Stop_IT(&g_gtimx_handle);
    HAL_TIM_Base_DeInit(&g_gtimx_handle);

    g_gtimx_handle.Instance = GTIM_TIMX;
    g_gtimx_handle.Init.Prescaler = psc;
    g_gtimx_handle.Init.CounterMode = TIM_COUNTERMODE_UP;
    g_gtimx_handle.Init.Period = arr;
    g_gtimx_handle.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
    g_gtimx_handle.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;

    HAL_TIM_Base_Init(&g_gtimx_handle);

    g_gtim_it_counts = 0U;
    g_isr_overrun_count = 0U;
    g_dma_busy = 0U;
    g_dma_pending_mask = 0U;
    g_dma_done_mask = 0U;
    g_dma_fail_streak = 0U;
    memset((void *)g_dma_start_ok_count, 0, sizeof(g_dma_start_ok_count));
    memset((void *)g_dma_cplt_count, 0, sizeof(g_dma_cplt_count));
    memset((void *)g_dma_error_count, 0, sizeof(g_dma_error_count));
    g_dma_abort_count = 0U;
    g_dma_finish_count = 0U;
    g_dma_start_fail_count = 0U;
    g_last_start_fail_spi = 0xFFU;
    g_last_error_spi = 0xFFU;
    g_last_abort_pending_mask = 0U;
    g_last_abort_done_mask = 0U;
    s_isr_frame_cycles = gtim_calc_frame_cycles(arr, psc);
    s_isr_overload_streak = 0U;
    s_isr_skip_next = 0U;
    g_isr_overload_count = 0U;
    g_isr_skip_count = 0U;
}

void HAL_TIM_Base_MspInit(TIM_HandleTypeDef *htim)
{
    if (htim->Instance == GTIM_TIMX)
    {
        GTIM_TIMX_CLK_ENABLE();
        HAL_NVIC_SetPriority(GTIM_TIMX_IRQn, 1, 0);
        HAL_NVIC_EnableIRQ(GTIM_TIMX_IRQn);
    }
}

static void gtim_dma_frame_from_isr(void)
{
    if (g_dma_busy != 0U)
    {
        g_isr_overrun_count++;
        return;
    }

    if (g_dma_fail_streak >= GTIM_DMA_MAX_FAIL_STREAK)
    {
        __HAL_TIM_DISABLE_IT(&g_gtimx_handle, TIM_IT_UPDATE);
        return;
    }

    g_dma_busy = 1U;
    g_dma_pending_mask = 0U;
    g_dma_done_mask = 0U;

    ads8319_start_convst();

    for (uint8_t spi = 0U; spi < SPI_NUM; spi++)
    {
        uint8_t bytes;
        HAL_StatusTypeDef ret;

        if (g_spi_adc_cnt[spi] == 0U)
        {
            continue;
        }

        bytes = gtim_dma_size_bytes(spi);
        g_dma_pending_mask |= (uint8_t)(1U << spi);
        ret = spi_read_write_dma_start((unsigned int)(spi + 1U),
                                       &spi_tx_buffer[0],
                                       &spi_rx_buffer[spi][0],
                                       bytes);
        if (ret != HAL_OK)
        {
            g_dma_pending_mask &= (uint8_t)~(1U << spi);
            g_dma_start_fail_count++;
            g_last_start_fail_spi = spi;
            gtim_abort_frame_from_isr();
            return;
        }

        g_dma_start_ok_count[spi]++;
    }

    if (g_dma_pending_mask == 0U)
    {
        ads8319_stop_transfer();
        g_dma_busy = 0U;
        return;
    }

    /* 三路 DMA 并行搬运，帧内同步轮询 TC 标志收尾（不再用 3 个嵌套 DMA 中断：
     * 原方案 TIM2 ISR ~3.5µs + 3 个 DMA ISR ~3~5µs 顶到 9.77µs 帧边界，导致 ~1/3 帧被跳过）。
     * 最慢一路为 SPI4：3ch=2B@25MHz≈0.64µs，24ch=16B@25MHz≈5.12µs。
     * RX 缓冲的 cache 失效已在 spi_read_write_dma_start() 启动前完成，此处可直接读。 */
    for (uint8_t spi = 0U; spi < SPI_NUM; spi++)
    {
        if ((g_dma_pending_mask & (uint8_t)(1U << spi)) == 0U)
        {
            continue;
        }

        if (spi_dma_rx_poll_done((unsigned int)(spi + 1U), GTIM_DMA_POLL_LOOPS) == 0U)
        {
            g_dma_error_count[spi]++;
            g_last_error_spi = spi;
            gtim_abort_frame_from_isr();
            return;
        }

        spi_dma_rx_poll_finish((unsigned int)(spi + 1U));
        g_dma_cplt_count[spi]++;
        g_dma_done_mask |= (uint8_t)(1U << spi);
        gtim_copy_rx_to_adc_buf(spi);
    }

    ads8319_stop_transfer();

    for (uint8_t i = 0U; i < g_write_cnt; i++)
    {
        (void)cb_write_u16(g_cb_ch[g_write_ch[i]],
                           g_adc_buf[g_write_spi[i]][g_write_pos[i]]);
    }

    g_dma_finish_count++;
    g_dma_pending_mask = 0U;
    g_dma_done_mask = 0U;
    g_dma_fail_streak = 0U;
    g_dma_busy = 0U;
}

void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
    uint32_t t0;
    uint32_t elapsed;

    if (htim->Instance != GTIM_TIMX)
    {
        return;
    }

    g_gtim_it_counts++;
    gtim_rebuild_write_map_if_needed();

    if (AdcCollectorGetMode() == ADC_COLLECT_MODE_POLLING)
    {
        gtim_collect_frame_polling();
        return;
    }

    if (s_isr_skip_next != 0U)
    {
        /* 上一帧 ISR 耗时已逼近帧周期：本帧主动跳过，把完整帧周期让给主循环，
         * 避免 ISR 连续占满 CPU 导致主循环永远得不到执行（表现为固件卡死）。 */
        s_isr_skip_next = 0U;
        g_isr_skip_count++;
        return;
    }

    t0 = DWT->CYCCNT;
    gtim_dma_frame_from_isr();

    /* 记录单帧 ISR 实测最大耗时，供标定 ADC_FRAME_FIXED_NS */
    elapsed = DWT->CYCCNT - t0;
    if (elapsed > s_isr_max_cycles)
    {
        s_isr_max_cycles = elapsed;
    }

    /* 过载判定：单帧 ISR 耗时 >= 帧周期（正常配置如 3ch@102400 ISR < 帧周期，不会触发）
     * 记为过载，连续多帧过载则跳 1 帧让路 */
    if (s_isr_frame_cycles != 0U)
    {
        if (elapsed >= s_isr_frame_cycles)
        {
            if (s_isr_overload_streak < 255U)
            {
                s_isr_overload_streak++;
            }
            if (s_isr_overload_streak >= GTIM_ISR_OVERLOAD_STREAK)
            {
                s_isr_overload_streak = 0U;
                s_isr_skip_next = 1U;
                g_isr_overload_count++;
            }
        }
        else
        {
            s_isr_overload_streak = 0U;
        }
    }
}

void HAL_SPI_TxRxCpltCallback(SPI_HandleTypeDef *hspi)
{
    unsigned int spi_periph = spi_get_periph_from_instance(hspi->Instance);
    uint8_t spi_idx;
    uint8_t mask;
    uint8_t bytes;

    if ((spi_periph < SPI1_SPI) || (spi_periph > SPI3_SPI) || (g_dma_busy == 0U))
    {
        return;
    }

    spi_idx = (uint8_t)(spi_periph - 1U);
    mask = (uint8_t)(1U << spi_idx);

    if ((g_dma_pending_mask & mask) == 0U)
    {
        return;
    }

    bytes = gtim_dma_size_bytes(spi_idx);
    gtim_invalidate_spi_rx_cache(spi_idx, bytes);
    gtim_copy_rx_to_adc_buf(spi_idx);

    g_dma_cplt_count[spi_idx]++;
    g_dma_done_mask |= mask;
    if (g_dma_done_mask == g_dma_pending_mask)
    {
        gtim_finish_frame_from_isr();
    }
}

void HAL_SPI_ErrorCallback(SPI_HandleTypeDef *hspi)
{
    unsigned int spi_periph = spi_get_periph_from_instance(hspi->Instance);

    if ((spi_periph >= SPI1_SPI) && (spi_periph <= SPI3_SPI) && (g_dma_busy != 0U))
    {
        g_last_error_spi = (uint8_t)(spi_periph - 1U);
        g_dma_error_count[g_last_error_spi]++;
        gtim_abort_frame_from_isr();
    }
}

void GTIM_TIMX_IRQHandler(void)
{
    HAL_TIM_IRQHandler(&g_gtimx_handle);
}

void gtim_timx_cfg(uint16_t arr, uint16_t psc)
{
    if (g_gtimx_handle.State == HAL_TIM_STATE_RESET)
    {
        g_gtimx_handle.Instance = GTIM_TIMX;
        g_gtimx_handle.Init.Prescaler = psc;
        g_gtimx_handle.Init.CounterMode = TIM_COUNTERMODE_UP;
        g_gtimx_handle.Init.Period = arr;
        g_gtimx_handle.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
        g_gtimx_handle.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
        HAL_TIM_Base_Init(&g_gtimx_handle);
    }
    else
    {
        gtim_timx_stop();

        __HAL_TIM_SET_PRESCALER(&g_gtimx_handle, psc);
        __HAL_TIM_SET_AUTORELOAD(&g_gtimx_handle, arr);
        __HAL_TIM_SET_COUNTER(&g_gtimx_handle, 0);
        g_gtimx_handle.Instance->EGR = TIM_EGR_UG;
        __HAL_TIM_CLEAR_FLAG(&g_gtimx_handle, TIM_FLAG_UPDATE);
    }

    g_gtim_it_counts = 0U;
    g_isr_overrun_count = 0U;
    g_dma_busy = 0U;
    g_dma_pending_mask = 0U;
    g_dma_done_mask = 0U;
    g_dma_fail_streak = 0U;
    memset((void *)g_dma_start_ok_count, 0, sizeof(g_dma_start_ok_count));
    memset((void *)g_dma_cplt_count, 0, sizeof(g_dma_cplt_count));
    memset((void *)g_dma_error_count, 0, sizeof(g_dma_error_count));
    g_dma_abort_count = 0U;
    g_dma_finish_count = 0U;
    g_dma_start_fail_count = 0U;
    g_last_start_fail_spi = 0xFFU;
    g_last_error_spi = 0xFFU;
    g_last_abort_pending_mask = 0U;
    g_last_abort_done_mask = 0U;
    s_isr_frame_cycles = gtim_calc_frame_cycles(arr, psc);
    s_isr_overload_streak = 0U;
    s_isr_skip_next = 0U;
    g_isr_overload_count = 0U;
    g_isr_skip_count = 0U;
    s_isr_max_cycles = 0U;
}

void gtim_timx_start(void)
{
    g_dma_fail_streak = 0U;
    __HAL_TIM_CLEAR_FLAG(&g_gtimx_handle, TIM_FLAG_UPDATE);
    __HAL_TIM_ENABLE_IT(&g_gtimx_handle, TIM_IT_UPDATE);
    __HAL_TIM_ENABLE(&g_gtimx_handle);
}

void gtim_timx_stop(void)
{
    __HAL_TIM_DISABLE(&g_gtimx_handle);
    __HAL_TIM_DISABLE_IT(&g_gtimx_handle, TIM_IT_UPDATE);
    __HAL_TIM_CLEAR_FLAG(&g_gtimx_handle, TIM_FLAG_UPDATE);

    if (g_dma_busy != 0U)
    {
        gtim_abort_frame_from_isr();
    }
}

uint32_t get_gtim_interrupt_count(void)
{
    return g_gtim_it_counts;
}

static void ticks_timx_int_init(void)
{
    TIM_ClockConfigTypeDef sClockSourceConfig = {0};

    TICKS_TIMX_CLK_ENABLE();

    g_timx_ticks_handle.Instance = TICKS_TIMX;
    g_timx_ticks_handle.Init.Prescaler = TICKS_TIMX_PRESCALER - 1;
    g_timx_ticks_handle.Init.CounterMode = TIM_COUNTERMODE_UP;
    g_timx_ticks_handle.Init.Period = TICKS_TIMX_PERIOD;
    g_timx_ticks_handle.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
    g_timx_ticks_handle.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;

    HAL_TIM_Base_Init(&g_timx_ticks_handle);
    sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_INTERNAL;
    HAL_TIM_ConfigClockSource(&g_timx_ticks_handle, &sClockSourceConfig);
}

void ticks_timx_start(void)
{
    ticks_timx_int_init();
    __HAL_TIM_CLEAR_FLAG(&g_timx_ticks_handle, TIM_FLAG_UPDATE);
    HAL_TIM_Base_Start(&g_timx_ticks_handle);
}

uint32_t ticks_timx_get_counter(void)
{
    return __HAL_TIM_GET_COUNTER(&g_timx_ticks_handle);
}

void ticks_timx_reset_counter(void)
{
    __HAL_TIM_SET_COUNTER(&g_timx_ticks_handle, 0);
}
