#include "./BSP/ADS8319/ads8319.h"
#include "./BSP/SPI/spi.h"
#include "string.h"
#include "./SYSTEM/delay/delay.h"

volatile unsigned char current_rx_buffer = 0;
volatile unsigned char ready_rx_buffer = 0;
volatile unsigned int transfer_count = 0;

/* 每路独占一条 32B cache line（行距 32 字节），可单条 DCIMVAC 失效、互不干扰 */
unsigned char spi_rx_buffer[SPI_USED_MAX][32] __attribute__((aligned(32)));
unsigned char spi_tx_buffer[TOTAL_DATA_BYTES] __attribute__((aligned(32)));

void ads8319_common_gpio_init(void)
{
    GPIO_InitTypeDef gpio_init_struct = {0};

    ADS8319_CONVST_CLK_ENABLE();
    ADS8319_1_IRQ_CLK_ENABLE();
    ADS8319_2_IRQ_CLK_ENABLE();
    ADS8319_3_IRQ_CLK_ENABLE();

    gpio_init_struct.Pin = ADS8319_CONVST_PIN;
    gpio_init_struct.Mode = GPIO_MODE_OUTPUT_PP;
    gpio_init_struct.Pull = GPIO_PULLUP;
    gpio_init_struct.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    HAL_GPIO_Init(ADS8319_CONVST_GPIO, &gpio_init_struct);

    gpio_init_struct.Pin = ADS8319_1_IRQ_PIN | ADS8319_2_IRQ_PIN | ADS8319_3_IRQ_PIN;
    gpio_init_struct.Mode = GPIO_MODE_INPUT;
    HAL_GPIO_Init(ADS8319_1_IRQ_GPIO, &gpio_init_struct);

    ADS8319_CONVST_LOW();
}

void ads8319_spi_gpio_init(unsigned int spi_periph)
{
    spi_init(spi_periph);
}

static void ads8319_dwt_ensure_enabled(void)
{
    if ((CoreDebug->DEMCR & CoreDebug_DEMCR_TRCENA_Msk) == 0U)
    {
        CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
        __DSB();
    }
    if ((DWT->CTRL & DWT_CTRL_CYCCNTENA_Msk) == 0U)
    {
        DWT->CYCCNT = 0U;
        __DSB();
        DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    }
}

/* 基于 DWT->CYCCNT 的纳秒级忙等，精度约 1 个 CPU 周期（600MHz 下 ~1.7ns） */
void ads8319_delay_ns(uint32_t ns)
{
    uint32_t cycles;
    uint32_t start;

    if (ns == 0U)
    {
        return;
    }

    ads8319_dwt_ensure_enabled();

    cycles = (uint32_t)(((uint64_t)ns * (SystemCoreClock / 1000000U)) / 1000U);
    if (cycles == 0U)
    {
        return;
    }

    start = DWT->CYCCNT;
    while ((int32_t)(DWT->CYCCNT - start) < (int32_t)cycles)
    {
    }
}

void ads8319_start_convst(void)
{
    ADS8319_CONVST_HIGH();
    ads8319_delay_ns(ADS8319_T_CONV_NS);
}

void ads8319_stop_transfer(void)
{
    ADS8319_CONVST_LOW();
}

void ads8319_read_daisy_chain(unsigned int spi_periph, uint16_t *adc_data)
{
    uint8_t i;

    spi_read_write_byte(spi_periph, &spi_tx_buffer[0], &spi_rx_buffer[spi_periph - 1U][0], TOTAL_DATA_BYTES);
    for (i = 0U; i < ADS8319_CHAIN_LENGTH; i++)
    {
        adc_data[i] = spi_rx_buffer[spi_periph - 1U][2U * i];
        adc_data[i] = (uint16_t)((adc_data[i] << 8) | spi_rx_buffer[spi_periph - 1U][2U * i + 1U]);
    }
}

void ads8319_read_daisy_chain_fast(uint32_t spi_periph, uint8_t adc_num, uint16_t *adc_data)
{
    uint8_t i;
    uint8_t bytes = (uint8_t)((adc_num * ADS8319_DATA_BITS + 7U) / 8U);

    spi_read_write_byte_fast(spi_periph, &spi_tx_buffer[0], &spi_rx_buffer[spi_periph - 1U][0], bytes);
    for (i = 0U; i < adc_num; i++)
    {
        adc_data[i] = spi_rx_buffer[spi_periph - 1U][2U * i];
        adc_data[i] = (uint16_t)((adc_data[i] << 8) | spi_rx_buffer[spi_periph - 1U][2U * i + 1U]);
    }
}
