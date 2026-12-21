#ifndef __SPI_H
#define __SPI_H

#include "./SYSTEM/sys/sys.h"

extern SPI_HandleTypeDef g_spi_handle[3];
extern DMA_HandleTypeDef g_spi_dma_rx_handle[3];

/******************************************************************************************/
#define SPI_USED_MAX                    3

/* SPI1 */
#define SPI1_SPIx                       SPI1
#define SPI1_SPI                        1
#define SPI1_SPI_CLK_ENABLE()           do{ __HAL_RCC_SPI1_CLK_ENABLE(); }while(0)
#define SPI1_SCK_GPIO_PORT              GPIOG
#define SPI1_SCK_GPIO_PIN               GPIO_PIN_11
#define SPI1_SCK_GPIO_AF                GPIO_AF5_SPI1
#define SPI1_SCK_GPIO_CLK_ENABLE()      do{ __HAL_RCC_GPIOG_CLK_ENABLE();}while(0)
#define SPI1_MISO_GPIO_PORT             GPIOB
#define SPI1_MISO_GPIO_PIN              GPIO_PIN_4
#define SPI1_MISO_GPIO_AF               GPIO_AF5_SPI1
#define SPI1_MISO_GPIO_CLK_ENABLE()     do{ __HAL_RCC_GPIOB_CLK_ENABLE(); }while(0)
#define SPI1_MOSI_GPIO_PORT             GPIOB
#define SPI1_MOSI_GPIO_PIN              GPIO_PIN_5
#define SPI1_MOSI_GPIO_AF               GPIO_AF5_SPI1
#define SPI1_MOSI_GPIO_CLK_ENABLE()     do{ __HAL_RCC_GPIOB_CLK_ENABLE(); }while(0)

/* SPI2 */
#define SPI2_SPIx                       SPI2
#define SPI2_SPI                        2
#define SPI2_SPI_CLK_ENABLE()           do{ __HAL_RCC_SPI2_CLK_ENABLE(); }while(0)
#define SPI2_SCK_GPIO_PORT              GPIOD
#define SPI2_SCK_GPIO_PIN               GPIO_PIN_3
#define SPI2_SCK_GPIO_AF                GPIO_AF5_SPI2
#define SPI2_SCK_GPIO_CLK_ENABLE()      do{ __HAL_RCC_GPIOD_CLK_ENABLE();}while(0)
#define SPI2_MISO_GPIO_PORT             GPIOC
#define SPI2_MISO_GPIO_PIN              GPIO_PIN_2
#define SPI2_MISO_GPIO_AF               GPIO_AF5_SPI2
#define SPI2_MISO_GPIO_CLK_ENABLE()     do{ __HAL_RCC_GPIOC_CLK_ENABLE(); }while(0)
#define SPI2_MOSI_GPIO_PORT             GPIOC
#define SPI2_MOSI_GPIO_PIN              GPIO_PIN_1
#define SPI2_MOSI_GPIO_AF               GPIO_AF5_SPI2
#define SPI2_MOSI_GPIO_CLK_ENABLE()     do{ __HAL_RCC_GPIOC_CLK_ENABLE(); }while(0)

/* SPI4 波特率分频：SPI45 内核时钟 = PLL2Q = 100MHz
 * /4 -> 25MHz（默认，8 片菊花链留时序余量）
 * /2 -> 50MHz（ADS8319 SCLK 上限，需确认信号完整性后再切） */
#define SPI4_BAUD_PRESCALER             SPI_BAUDRATEPRESCALER_4

/* SPI3 -> SPI4 */
#define SPI3_SPIx                       SPI4
#define SPI3_SPI                        3
#define SPI3_SPI_CLK_ENABLE()           do{ __HAL_RCC_SPI4_CLK_ENABLE(); }while(0)
#define SPI3_SCK_GPIO_PORT              GPIOE
#define SPI3_SCK_GPIO_PIN               GPIO_PIN_2
#define SPI3_SCK_GPIO_AF                GPIO_AF5_SPI4
#define SPI3_SCK_GPIO_CLK_ENABLE()      do{ __HAL_RCC_GPIOE_CLK_ENABLE();}while(0)
#define SPI3_MISO_GPIO_PORT             GPIOE
#define SPI3_MISO_GPIO_PIN              GPIO_PIN_13
#define SPI3_MISO_GPIO_AF               GPIO_AF5_SPI4
#define SPI3_MISO_GPIO_CLK_ENABLE()     do{ __HAL_RCC_GPIOE_CLK_ENABLE(); }while(0)
#define SPI3_MOSI_GPIO_PORT             GPIOE
#define SPI3_MOSI_GPIO_PIN              GPIO_PIN_14
#define SPI3_MOSI_GPIO_AF               GPIO_AF5_SPI4
#define SPI3_MOSI_GPIO_CLK_ENABLE()     do{ __HAL_RCC_GPIOE_CLK_ENABLE(); }while(0)

/*********************************************************************************************************/

void spi_init(unsigned int spi_periph);
unsigned char spi_read_write_byte(unsigned int spi_periph, unsigned char *txdata, unsigned char *rxdata, unsigned char size);
void spi_set_speed(unsigned int spi_periph, unsigned int speed);

unsigned char spi_read_write_byte_fast(unsigned int spi_periph, unsigned char *txdata, unsigned char *rxdata, unsigned char size);
unsigned char spi_read_bulk_fast(unsigned int spi_periph, unsigned char *rxdata, unsigned char size);
unsigned char spi_read_write_halfword_fast(unsigned int spi_periph, uint16_t *txdata, uint16_t *rxdata, unsigned char size);
unsigned char spi_read_ads8319_chain_fast(unsigned int spi_periph, uint16_t *adc_data);

HAL_StatusTypeDef spi_read_write_dma_start(unsigned int spi_periph, const uint8_t *txdata, uint8_t *rxdata, uint16_t size);
void spi_dma_stop(unsigned int spi_periph);
uint8_t spi_dma_rx_poll_done(unsigned int spi_periph, uint32_t max_loops);
void spi_dma_rx_poll_finish(unsigned int spi_periph);
uint8_t spi_get_index(unsigned int spi_periph);
unsigned int spi_get_periph_from_instance(SPI_TypeDef *instance);

#endif
