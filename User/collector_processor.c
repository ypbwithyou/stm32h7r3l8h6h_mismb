#include "collector_processor.h"
#include "./BSP/TIMER/gtim.h"
#include "./BSP/ADS8319/ads8319.h"
#include "dataType.h"

#include "usbd_cdc_if.h"

CircularBuffer *g_cb_ch[ADC_CH_TOTAL]; // 24通道环形缓冲区
uint32_t g_ch_enable_mask = 0xFFFFFF;  // 默认全部24通道使能
uint8_t g_enabled_chs[ADC_CH_TOTAL] = {0};
uint8_t g_enabled_ch_cnt = 0;
uint8_t g_spi_adc_cnt[SPI_NUM];
volatile uint8_t g_adc_conv_ready = 0;
volatile uint32_t g_cb_overflow_cnt = 0;
static volatile AdcCollectMode g_adc_collect_mode = ADC_COLLECT_MODE_DMA;

int8_t collect_cb_init_all(uint32_t cb_len_per_ch)
{
    for (int i = 0; i < ADC_CH_TOTAL; i++)
    {
        g_cb_ch[i] = cb_init(cb_len_per_ch);
        if (!g_cb_ch[i])
        {
            /* 回滚已分配的缓冲区 */
            for (int j = 0; j < i; j++)
            {
                cb_free(g_cb_ch[j]);
                g_cb_ch[j] = NULL;
            }
            return RET_ERROR;
        }
    }
    return RET_OK;
}

void collect_cb_free_all(void)
{
}

void AdcCbClear(void)
{
    for (int i = 0; i < ADC_CH_TOTAL; i++)
        if (g_cb_ch[i])
            cb_clear(g_cb_ch[i]);
}

/* 从中断/DMA回调中调用，spi_idx: 0~2, adc_data: 8个通道数据 */
void adc_write_spi_channels(uint8_t spi_idx, const uint16_t adc_data[SPI_CH_NUM],
                            uint32_t timestamp)
{
    for (uint8_t adc = 0; adc < SPI_CH_NUM; adc++)
    {
        uint8_t ch = spi_idx * SPI_CH_NUM + adc;
        if (!(g_ch_enable_mask & (1u << ch)))
            continue; // 通道未使能，跳过
        /* cb_write 写入2字节（uint16_t） */
        cb_write(g_cb_ch[ch], (const char *)&adc_data[adc], ADC_DATA_LEN);
    }
    (void)timestamp; /* 如需时间戳，可另建时间戳缓冲 */
}

void CfgAdcSampleRate(uint32_t sample_rate)
{
    if (sample_rate == 0 || sample_rate > 500000)
    {
        usb_printf("CfgAdcSampleRate: invalid rate %lu (1~500000Hz)", sample_rate);
        return;
    }

    const uint32_t tim_freq = 300000000;

    uint32_t best_arr = 0, best_psc = 0;
    uint32_t best_error = UINT32_MAX;

    /*
     * 总分频 N = tim_freq / sample_rate
     * 枚举 arr，psc = N/(arr+1) - 1
     * arr 范围：高频时小arr，低频时大arr
     */
    uint32_t N = tim_freq / sample_rate; // 理想总计数

    /* arr 从小到大枚举，范围 9~65535 */
    for (uint32_t arr = 9; arr <= 65535; arr++)
    {
        uint32_t divisor = arr + 1;

        /* 跳过 psc 为 0 或超出 16bit 的组合 */
        if (N < divisor)
            break; // psc 会小于 0

        uint32_t psc = (N / divisor);
        if (psc == 0)
            continue;
        if (psc > 65536)
            continue;

        /* 检查 psc 和 psc-1 两个候选（补偿整除误差）*/
        for (uint32_t p = (psc > 1 ? psc - 1 : 1); p <= psc + 1; p++)
        {
            if (p == 0 || p > 65536)
                continue;

            uint32_t actual_rate = tim_freq / (p * divisor);
            uint32_t error = (actual_rate > sample_rate) ? (actual_rate - sample_rate) : (sample_rate - actual_rate);

            if (error < best_error)
            {
                best_error = error;
                best_arr = arr;
                best_psc = p - 1; // HAL 传入的是 psc-1

                if (error == 0)
                    goto done; // 完美匹配直接退出
            }
        }
    }

done:
{
    uint32_t actual = tim_freq / ((best_psc + 1) * (best_arr + 1));
    float error_ppm = (float)best_error / sample_rate * 1e6f;

    usb_printf("Target:%6luHz | Actual:%6luHz | Err:%lu(%.1fppm) | arr:%5lu psc:%5lu",
               sample_rate, actual, best_error, error_ppm, best_arr, best_psc);

    gtim_timx_cfg((uint16_t)best_arr, (uint16_t)best_psc);
}
}

/* ===================== 采集帧时间预算（决定 DMA / Polling 模式） =====================
 * SPI 总线时钟：SPI1/SPI2 取 PLL1Q(240MHz)/8 = 30MHz；SPI4(代码中 SPI3_SPI) 取 PLL2Q(100MHz)/8 = 12.5MHz。
 * 每帧耗时 = CONVST 转换等待 + 菊花链移位时间 + 帧固定开销。
 *   DMA：三路并行移位，取最慢一路；Polling：三路顺序移位，取总和。
 * 固定开销为精简后路径的估算值（ISR 入口/退出、DMA 装载、每路完成回调、cb_write），实测后可微调。
 */
#define ADC_SPI1_CLK_HZ          30000000UL
#define ADC_SPI2_CLK_HZ          30000000UL
#define ADC_SPI4_CLK_HZ          12500000UL
#define ADC_DMA_FIXED_NS         1800UL
#define ADC_POLL_FIXED_NS        800UL
#define ADC_POLL_BUS_OVERHEAD_NS 200UL
/* 预算安全余量：要求 帧周期 * 5 >= 需求 * 6（约 20% 余量） */
#define ADC_BUDGET_MARGIN_NUM    6UL
#define ADC_BUDGET_MARGIN_DEN    5UL

typedef struct
{
    uint32_t period_ns;     /* 帧周期 */
    uint32_t dma_need_ns;   /* DMA 模式每帧需求 */
    uint32_t poll_need_ns;  /* Polling 模式每帧需求 */
    uint8_t dma_ok;         /* 预算内可走 DMA */
    uint8_t poll_ok;        /* 预算内且通道数允许可走 Polling */
} AdcCollectBudget_t;

static void adc_collect_budget(uint32_t rate_hz, uint8_t ch_cnt, AdcCollectBudget_t *b)
{
    static const uint32_t bus_clk[SPI_NUM] = {ADC_SPI1_CLK_HZ, ADC_SPI2_CLK_HZ, ADC_SPI4_CLK_HZ};
    uint32_t max_shift_ns = 0U;
    uint32_t sum_shift_ns = 0U;

    b->period_ns = 0U;
    b->dma_need_ns = 0U;
    b->poll_need_ns = 0U;
    b->dma_ok = 0U;
    b->poll_ok = 0U;

    if (rate_hz == 0U)
    {
        return;
    }

    b->period_ns = (uint32_t)(1000000000ULL / (uint64_t)rate_hz);

    for (uint8_t spi = 0U; spi < SPI_NUM; spi++)
    {
        uint32_t bytes = (uint32_t)g_spi_adc_cnt[spi] * ADC_DATA_LEN;
        uint32_t shift_ns;

        if (bytes == 0U)
        {
            continue;
        }
        shift_ns = (uint32_t)(((uint64_t)bytes * 8ULL * 1000000000ULL) / (uint64_t)bus_clk[spi]);
        if (shift_ns > max_shift_ns)
        {
            max_shift_ns = shift_ns;
        }
        sum_shift_ns += shift_ns + ADC_POLL_BUS_OVERHEAD_NS;
    }

    b->dma_need_ns = (uint32_t)ADS8319_CONV_WAIT_NS + max_shift_ns + ADC_DMA_FIXED_NS;
    b->poll_need_ns = (uint32_t)ADS8319_CONV_WAIT_NS + sum_shift_ns + ADC_POLL_FIXED_NS;

    if (b->period_ns * ADC_BUDGET_MARGIN_DEN >= b->dma_need_ns * ADC_BUDGET_MARGIN_NUM)
    {
        b->dma_ok = 1U;
    }
    if ((ch_cnt > 0U) && (ch_cnt <= ADC_POLL_MAX_CHANNELS) &&
        (b->period_ns * ADC_BUDGET_MARGIN_DEN >= b->poll_need_ns * ADC_BUDGET_MARGIN_NUM))
    {
        b->poll_ok = 1U;
    }
}

uint32_t AdcCollectorMatchSampleRate(uint32_t requested_rate, uint8_t enabled_ch_cnt)
{
    AdcCollectBudget_t budget;

    if ((requested_rate == 0U) || (enabled_ch_cnt == 0U))
    {
        return 0U;
    }

    /* 超过当前配置下的 DMA 能力时，若满足 Polling 预算（通道数 <= 3）仍允许；
     * 两者都超出预算才拒绝。 */
    adc_collect_budget(requested_rate, enabled_ch_cnt, &budget);
    if ((budget.dma_ok == 0U) && (budget.poll_ok == 0U))
    {
        usb_printf("[CollectCfg] reject %luHz: period=%luns dma_need=%luns poll_need=%luns ch=%u\r\n",
                   (unsigned long)requested_rate,
                   (unsigned long)budget.period_ns,
                   (unsigned long)budget.dma_need_ns,
                   (unsigned long)budget.poll_need_ns,
                   (unsigned int)enabled_ch_cnt);
        return 0U;
    }

    for (uint32_t i = 0U; i < g_ida_ch_rate_count; i++)
    {
        uint32_t candidate = (uint32_t)g_ida_ch_rate[i].ch_cfg_value;
        if (candidate == requested_rate)
        {
            return requested_rate;
        }
        if (candidate > requested_rate)
        {
            break;
        }
    }

    return 0U;
}

AdcCollectMode AdcCollectorSelectMode(uint32_t sample_rate)
{
    AdcCollectBudget_t budget;

    adc_collect_budget(sample_rate, g_enabled_ch_cnt, &budget);

    if (budget.dma_ok != 0U)
    {
        g_adc_collect_mode = ADC_COLLECT_MODE_DMA;
    }
    else if (budget.poll_ok != 0U)
    {
        /* 超出 DMA 采集极限：退回 Polling（仅允许 <=3 通道且预算内） */
        g_adc_collect_mode = ADC_COLLECT_MODE_POLLING;
    }
    else
    {
        /* MatchSampleRate 已拦截；这里保底走 DMA，避免出现未初始化模式 */
        g_adc_collect_mode = ADC_COLLECT_MODE_DMA;
    }

    usb_printf("[CollectCfg] budget: rate=%luHz period=%luns dma_need=%luns(%s) poll_need=%luns(%s) ch=%u -> %s\r\n",
               (unsigned long)sample_rate,
               (unsigned long)budget.period_ns,
               (unsigned long)budget.dma_need_ns,
               (budget.dma_ok != 0U) ? "OK" : "OVER",
               (unsigned long)budget.poll_need_ns,
               (budget.poll_ok != 0U) ? "OK" : "OVER",
               (unsigned int)g_enabled_ch_cnt,
               (g_adc_collect_mode == ADC_COLLECT_MODE_DMA) ? "DMA" : "POLL");

    return (AdcCollectMode)g_adc_collect_mode;
}

AdcCollectMode AdcCollectorGetMode(void)
{
    return (AdcCollectMode)g_adc_collect_mode;
}

/**
 * @brief  ADC采集控制函数
 * @param  采集运行状态
 * @retval 无
 */
void AdcCollectorContrl(uint8_t run_status)
{
    if (run_status)
    {
        gtim_timx_start();
    }
    else
    {
        gtim_timx_stop();
    }
}
