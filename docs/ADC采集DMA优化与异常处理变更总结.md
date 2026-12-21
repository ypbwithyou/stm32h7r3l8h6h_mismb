# ADC 采集链路 DMA 优化与异常处理变更总结

> 工程：`stm32h7r3l8h6h_mismb`（STM32H7R3L8H6H，Keil MDK，ARMCLANG V6.22）
> 对象：ADS8319 菊花链（3 路 SPI × 8 片 = 24 通道）采集链路
> 对应提交：`32e8e1f`（`1，优化dma,spi速度`）
> 关联文档：`docs/spi_dma采集链路分析与优化建议.md`（问题分析）、`docs/board_channel_mapping.md`（通道映射）

---

## 1. 背景与目标

早期采集链路每帧在 TIM2 中断里用 CPU 轮询方式逐字节读写 SPI，3 通道 @102400 时通过关闭中断/延时凑时序，通道数一多或走 DMA 后出现：

| 问题 | 现象 |
|------|------|
| 24 通道申请 51200 被拒 | 旧门槛 `requested > 25600 && enabled_ch_cnt > 3` 直接回退 25600 |
| 3 通道 @102400 实际只有 ~69k | DMA 完成路径每帧 4 个中断，把 9.77µs 帧周期挤满，约 1/3 帧被 `g_isr_overrun_count` 跳过 |
| 链接超限 | `L6220E: RW_IRAM1 size 466960 > 466944` |
| 24 通道使能后卡死 | ISR 占用/越界/异常后 `while(1)` 死等，主循环得不到执行 |
| 使能配置阶段假死 | 大量 `usb_printf` 在主机读得慢时每条阻塞 200ms |

本轮目标：
1. 3 路 SPI 全部走 DMA，3 通道 @102400 达到满速；
2. 24 通道在 25600 及以下稳定运行；
3. 采集异常（DMA 失败、ISR 过载、硬件异常、USB 阻塞）可检测、可恢复，不再死机；
4. 超过 3 通道且采样率 > 25600 的配置明确拒绝，避免上位机下发链路撑不住的组合。

---

## 2. 关键参数与帧预算

### 2.1 时钟与 SPI

| 项目 | 值 | 说明 |
|------|----|------|
| CPU | 600 MHz | Cortex-M7 |
| HCLK / TIM2 | 300 MHz | 定时器时钟 |
| PLL1Q | 240 MHz | SPI1/SPI2 时钟源，`/8` = 30 MHz |
| PLL2Q | 100 MHz | SPI4（代码宏 `SPI3_SPIx`）时钟源，`/4` = 25 MHz |
| SPI4 可选项 | `/2` = 50 MHz | 宏 `SPI4_BAUD_PRESCALER`，ADS8319 SCLK 上限，当前**未启用**，需验证信号完整性 |

### 2.2 帧周期与移位时间

| 通道数 | 采样率 | 帧周期 | 每路字节数 | 最慢一路移位（25MHz / 30MHz） |
|--------|--------|--------|-----------|------------------------------|
| 3 | 102400 | 9.77 µs | 2 B | SPI4 0.64 µs / SPI1/2 0.53 µs |
| 24 | 51200 | 19.53 µs | 16 B | SPI4 5.12 µs / SPI1/2 4.27 µs |
| 24 | 25600 | 39.06 µs | 16 B | SPI4 5.12 µs / SPI1/2 4.27 µs |
| 24 | 102400 | 9.77 µs | 16 B | SPI4 5.12 µs（加 CONVST 1.5µs、启动/收尾后已超帧周期） |

### 2.3 通道映射

- `spi_idx = ch % 3`，`adc_pos = ch / 3`，写回时 `ch = pos * 3 + spi`；
- `gtim_rebuild_write_map_if_needed()` 缓存 `g_ch_enable_mask` 与 `g_spi_adc_cnt`，配置不变时 ISR 不重建映射。

---

## 3. 修改内容（按模块）

### 3.1 `Drivers/BSP/TIMER/gtim.c` / `gtim.h` —— 采集状态机与异常保护

**混合采集方案（核心）**
- TIM2 更新中断内：`CONVST` 拉高 + DWT 精准延时 → 三路 `spi_read_write_dma_start()` 并行启动 → **在同一 ISR 内轮询 GPDMA `CSR.TCF`** → 停通道/清标志/关 SPE → 取数写 cb。
- 不再使用 3 个嵌套 DMA 完成中断（原方案 TIM2 ISR ~3.5µs + 3 个 DMA ISR ~3~5µs 顶到 9.77µs 帧边界，是 69k 的根因）。
- `GTIM_DMA_POLL_LOOPS = 4000`（约 33µs）仅作异常兜底，正常最慢一路 5.12µs。

**统计与诊断**
- `gtim_dma_stats_t` / `gtim_dma_stats_get()`：`tick / overrun / finish / abort / start_fail / fail_streak / cplt[3] / start_ok[3] / err[3] / overload / skip`。
- `ADC_DMA_STATS_DEBUG`（`gtim.h`，默认 0）：置 1 时主循环每秒打印一行 `[AdcStat]`。

**异常保护**
- `GTIM_DMA_MAX_FAIL_STREAK = 8`（`gtim.h`）：连续 8 帧 DMA 失败后 ISR 停掉 TIM 更新中断，避免每帧在 ISR 内空转轮询把 CPU 占满。
- `gtim_timx_start()` 清零 `g_dma_fail_streak`，重新使能采集可恢复。
- **ISR 过载保护**：DWT 测单帧 ISR 耗时，`elapsed >= 帧周期` 记一次过载，连续 4 帧过载则下一帧主动跳过（`overload/skip` 计数），把完整帧周期让给主循环。阈值取 100% 帧周期，避免误伤 3ch@102400（ISR 约 8µs / 帧 9.77µs）。
- 帧周期由 `gtim_calc_frame_cycles(arr, psc)` 计算：`(arr+1)*(psc+1)*2`（TIM2 300MHz → CPU 600MHz）。

**竞态修正**
- `finish/abort` 先清 `pending/done/fail_streak`，`__DMB()` 后最后清 `g_dma_busy`。

### 3.2 `Drivers/BSP/SPI/spi.c` / `spi.h` —— DMA 启动与收尾

- **GPDMA 寄存器直写启动**：`spi_dma_start_rx_fast()` 使用初始化时保存的 `s_dma_ctr1/ctr2/ccr` 快照，每帧直接写 `CSAR/CDAR/CTR1/CTR2/CBR1/CCR`，不再每帧走 `HAL_DMA_Start_IT`。
- **轮询模式**：`CCR = s_dma_ccr[idx] | DMA_CCR_EN`，不开任何 DMA 中断位；新增
  - `spi_dma_rx_poll_done()`：轮询 `CSR.TCF` 及错误标志（`DTEF/ULEF/USEF/TOF`），带最大循环次数；
  - `spi_dma_rx_poll_finish()`：停通道、写 `CFCR` 清标志、恢复 `hdma/hspi` 状态、`spi_finish_rx_frame()`。
- **轻量帧结束** `spi_finish_rx_frame()`：只关 SPE 并清标志，保持 `RXDMAEN`，下一帧只需写 `TSIZE` + `CSTART`。
- **cache 操作**：`spi_cache_clean_range()` / `spi_cache_invalidate_range()` 改为单行 `SCB->DCCMVAC` / `SCB->DCIMVAC` + `__DSB()`，替代 HAL 函数调用。
- **删除未使用的 TX DMA**：去掉 `g_spi_dma_tx_handle[3]` 与 `GPDMA1_Channel2/4/6_IRQHandler`，释放 360B RAM，解决链接超限；TX 仍由 CPU 写 `TXDR`。
- **SPI4 时钟**：新增 `SPI4_BAUD_PRESCALER`（默认 `SPI_BAUDRATEPRESCALER_4` = 25MHz；改 `/2` 可得 50MHz）。

### 3.3 `Drivers/BSP/ADS8319/ads8319.c` / `ads8319.h`

- `spi_rx_buffer` 改为 `[SPI_USED_MAX][32]`（行距 32 字节、32 字节对齐），每路独占一条 cache line，可单条 `DCIMVAC` 失效、互不干扰。
- `ADS8319_T_CONV_NS`（默认 1500ns）：`ads8319_start_convst()` 用 `ads8319_delay_ns()` 基于 `DWT->CYCCNT` 精确忙等，替代原来的 NOP 循环；`ads8319_dwt_ensure_enabled()` 自动置位 `TRCENA/CYCCNTENA`。

### 3.4 `Drivers/LIBS/lib_circular_buffer/CircularBuffer.h` / `.c`

- 恢复 SPSC 无锁环形缓冲（`head` 仅写端、`tail` 仅读端、容量 2 的幂、`__DMB()`）。
- 新增 `cb_write_u16()`：采集 ISR 专用，2 字节写入不跨环尾、无 `memcpy`、单次 `__DMB()`；空间不足时丢弃并累加 `g_cb_overflow_cnt`。
- 修复 `CircularBuffer.h` 缺 `<stdint.h>` 导致的编译错误。

### 3.5 `User/collector_processor.c`

- `AdcCollectorSelectMode()`：三路 SPI 恒走 DMA，采样率不再决定采集模式。
- `AdcCollectorMatchSampleRate()`：
  - 上限 `ADC_DMA_MAX_RATE = 500000`；
  - **门槛恢复**：`enabled_ch_cnt > 3 && requested_rate > 25600` 返回 0，由上层拒绝并让上位机回退 25600。
- `CfgAdcSampleRate()`：按 300MHz 枚举 `arr/psc` 找误差最小组合，配置 TIM2。

### 3.6 `User/usb_processor.c` / `.h` —— 数据发送与配置校验

- `USB_Display_Reply()`：
  - 所有使能通道 cb 都有整块（`BLOCK_LEN * ADC_DATA_LEN`）才发送；
  - 新增 `usbd_cdc_tx_busy()` 检查：上一帧 12KB 数据仍在途时直接跳过本圈，不阻塞等 200ms；
  - 统计 `g_usb_disp_block_cnt`、`g_usb_disp_notready_cnt`。
- `USB_CollectChCfg_Reply()`：
  - 校验 `nTotalChannelNum` 必须在 `1..ADC_CH_TOTAL`，防止越界读 `ChannelTableElem`；
  - 写 `g_enabled_chs[]` 前检查 `g_enabled_ch_cnt < ADC_CH_TOTAL`；
  - 拒绝时打印 `[CollectCfg] rejected: ...` 并返回 `PackReplyWithoutDatasParam(DVSARM_CSP_START_OK, -1)`。

### 3.7 `Middlewares/USB/USB_APP/usbd_cdc_if.c` / `.h`

- 新增 `usbd_cdc_tx_busy()`：`g_usbd_cdc_tx_done != 1` 时返回 1。
- `usb_printf()`：上一帧仍在途时**直接丢弃本条日志**，不再在 `usbd_cdc_tx_wait()` 里每条阻塞 200ms（使能配置阶段几十条日志导致“假死”的修复）。
- `usbd_cdc_tx_wait()`：保留 50µs 细粒度轮询（200ms 上限），供 `pack_data` 覆写共享缓冲前等待。

### 3.8 `User/ida_config.c` —— 主循环保护与故障上报

- 启动约 3 秒后读取 `TAMP->BKP1R`，若等于 `0xFA17C0DE` 则打印一次：
  `[Fault] type=.. CFSR=........ HFSR=........ BFAR=........ MMFAR=........ MSP=........`，随后清标记。
- 检测 `gtim_dma_fail_streak_get() >= GTIM_DMA_MAX_FAIL_STREAK` 且采集在跑时：自动 `run_flag=0`、`AdcCollectorContrl(0)`、`AdcCbClear()`，打印 `[AdcGuard] DMA failed N frames in a row, acquisition stopped`。
- 保留 `ADC_DMA_STATS_DEBUG` 诊断块（默认不编译）。

### 3.9 `User/stm32h7rsxx_it.c` —— 异常现场记录与自恢复

- `HardFault / MemManage / BusFault / UsageFault` 统一调用 `fault_record_and_reset()`：
  - 将 `type / CFSR / HFSR / BFAR / MMFAR / MSP` 写入 `TAMP->BKP1R ~ BKP7R`（H7RS 的备份寄存器属于 `TAMP`，`RTC_TypeDef` 无 `BKPxR` 成员）；
  - `BKP1R = 0xFA17C0DE` 作为有效标记；
  - `__DSB()` 后 `NVIC_SystemReset()` 自动复位，不再 `while(1)` 死等。

---

## 4. 实测结果

| 场景 | 结果 |
|------|------|
| 3 通道 @102400（DMA 混合轮询） | `tick=102400 overrun=0 finish=102400 abort=0 sfail=0 blk=400 ovf=0`，满速 |
| 24 通道 @51200（关闭诊断打印） | 可正常运行；曾因 `[AdcStat]` 文本插入 USB 二进制流卡死，`ADC_DMA_STATS_DEBUG=0` 后正常 |
| 24 通道 @102400 | 在线流式超出 USB CDC 带宽（需 4.915 MB/s，实测约 4.25 MB/s），不可用 |
| 24 通道 >25600 | 本轮新增门槛后应被拒绝并回退 25600（待上板验证） |
| 24 通道 @25600 | 帧周期 39.06µs，ISR 余量充足，可稳定运行 |

---

## 5. 已知限制与注意事项

1. **USB CDC 带宽上限约 4.25 MB/s**：24ch@102400 = 4.915 MB/s 超限；24ch@51200 = 2.46 MB/s（约 58%）。
2. **`ADC_DMA_STATS_DEBUG` 默认必须为 0**：`usb_printf` 会往二进制帧流中插入文本，24ch@51200 时会导致固件卡死；仅 3ch 定位时可临时置 1。
3. **RAM 余量极小**：`RW_IRAM1` 466944B 已用满，新增静态变量需先裁剪；`STACK` 4096B，构建报告最大栈 3860B（余量 236B），新增深层调用需注意。
4. **SPI4 50MHz 未启用**：`SPI4_BAUD_PRESCALER` 改 `/2` 可缩短 24ch 移位时间（16B 5.12→2.56µs），但需确认 ADS8319 SCLK 上限与信号完整性。
5. **ADS8319_T_CONV_NS = 1500ns**：可按手册 `t_conv` 与实测数据收紧（如 1200ns），收紧前需验证数据正确性。
6. **过载保护为兜底而非优化**：`elapsed >= 帧周期` 才触发；正常 3ch@102400 / 24ch@25600 不触发。
7. **异常自恢复**：HardFault 等会自动复位并记录到 `TAMP` 备份寄存器；若反复复位，抓 `[Fault]` 日志定位根因。

---

## 6. 测试与验证方法

1. **编译烧录**：Keil 打开 `Projects/MDK-ARM/atk_h7r3.uvprojx`，确认 `ADC_DMA_STATS_DEBUG == 0`。
2. **3ch@102400**：配置 3 通道 102400，观察上位机块速率；需要量化时可临时置 `ADC_DMA_STATS_DEBUG=1`，串口应看到 `tick=102400 overrun=0 finish=102400 blk=400 ovf=0`，测完置回 0。
3. **24ch 门槛**：配置 24 通道 51200，应收到 `[CollectCfg] rejected: enable_cnt=24 requested=51200 exceeds mode budget`，上位机回退 25600 后正常采集。
4. **异常日志**：
   - 自动停采集：`[AdcGuard] DMA failed N frames in a row, acquisition stopped`；
   - 异常复位后：`[Fault] type=1 CFSR=... HFSR=... BFAR=... MMFAR=... MSP=...`（type：1=HardFault、2=MemManage、3=BusFault、4=UsageFault）。
5. **回退开关**：`SPI4_BAUD_PRESCALER`、`ADS8319_T_CONV_NS`、`GTIM_DMA_MAX_FAIL_STREAK`、`GTIM_ISR_OVERLOAD_STREAK`、`ADC_DMA_STATS_DEBUG` 均为宏，可按需调整。

---

## 7. 变更文件一览

| 文件 | 主要变更 |
|------|----------|
| `Drivers/BSP/TIMER/gtim.c` / `gtim.h` | 混合轮询收尾、统计、过载保护、连续失败停中断、`GTIM_DMA_MAX_FAIL_STREAK`、`gtim_dma_fail_streak_get()` 声明 |
| `Drivers/BSP/SPI/spi.c` / `spi.h` | GPDMA 快照直写启动、`spi_dma_rx_poll_done/finish`、快速 cache 操作、删除 TX DMA handle/ISR、`SPI4_BAUD_PRESCALER` |
| `Drivers/BSP/ADS8319/ads8319.c` / `ads8319.h` | `spi_rx_buffer` 32B 行距、DWT 精准延时（`ads8319_delay_ns`） |
| `Drivers/LIBS/lib_circular_buffer/CircularBuffer.h` / `.c` | `<stdint.h>`、SPSC 无锁、`cb_write_u16()` |
| `User/collector_processor.c` | DMA 恒选、采样率匹配与 `>3ch && >25600` 门槛 |
| `User/usb_processor.c` / `.h` | 数据帧 busy 跳过、块/未就绪计数、通道数边界校验 |
| `Middlewares/USB/USB_APP/usbd_cdc_if.c` / `.h` | `usbd_cdc_tx_busy()`、`usb_printf` 非阻塞丢弃 |
| `User/ida_config.c` | 故障上报、`[AdcGuard]` 自动停采集、诊断统计块 |
| `User/stm32h7rsxx_it.c` | 异常现场写入 `TAMP->BKPxR` 并自动复位 |
