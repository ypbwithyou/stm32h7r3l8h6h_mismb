# SPI DMA 采集链路分析与优化建议

> 分析对象：`E:/Works/hhbj/stm32h7r3l8h6h_mismb`（STM32H7R3L8H6H，Keil MDK）
> 分析范围：工程结构、ADS8319 菊花链 SPI+DMA 采集逻辑、数据消费链路、风险与优化方向
> 说明：文中周期/耗时均为按主频与寄存器配置推算的**估算值**，需用 DWT 实测确认。

---

## 1. 工程结构

### 1.1 分层与目录

| 目录 | 内容 | 说明 |
|------|------|------|
| `User/` | 应用层：`main.c`、`ida_config.c`（初始化+主循环）、`usb_processor.c`（协议处理，3269 行）、`offline_processor.c`（离线采集/录盘）、`collector_processor.c`（采集公共逻辑）、`bridge_config.c`、`rs485_processor.c`、`dataType.c` | 应用与业务全部平铺，无中间服务层 |
| `Drivers/BSP/` | 板级驱动：`SPI/`、`ADS8319/`、`TIMER/gtim.c`、`ADS8922b/`、`SDNAND/`、`MMC/`、`RS485/`、`PCA9554A/`、`HYPERRAM/`、`NORFLASH/`、`LCD/` 等 | `gtim.c` 实际承担"采集状态机"，不只是定时器驱动 |
| `Drivers/SYSTEM/` | `sys.c`（时钟/MPU/Cache）、`delay`、`usart` | 正点原子模板 |
| `Drivers/LIBS/` | `lib_circular_buffer`、`lib_usb_protocol`、`lib_protocol`、`lib_dwt`、`lib_file_utils` 等 | 环形缓冲、USB 打包、DWT 计时 |
| `Drivers/STM32H7RSxx_HAL_Driver`、`Drivers/CMSIS` | ST HAL / CMSIS | 标准库 |
| `Middlewares/` | FATFS、USB Device(CDC)、MALLOC（分池内存管理）、USMART | `usbd_cdc_if.c` 内含 CDC 收发与 `usb_printf` |
| `Projects/MDK-ARM/` | `atk_h7r3.uvprojx` 等 | Keil 工程，唯一构建入口 |
| `docs/` | 板卡通道映射、桥路配置、子板协议 | 其中通道映射公式与代码不一致，见 §3 |
| `Output/` | 编译产物、`atk_h7r3.bin` | |
| `Tools/USB_Driver` | 驱动安装脚本 | |

### 1.2 实际参与编译的单元（重要）

Keil 工程中与采集相关的编译单元只有：
`main.c / stm32h7rsxx_it.c / collector_processor.c / ida_config.c / offline_processor.c / rs485_processor.c / usb_processor.c / dataType.c / bridge_config.c / spi.c / gtim.c / ads8319.c / CircularBuffer.c / usb_protocol.c / usbd_cdc_if.c` 等。

由此可确认：

- **在用的 ADC 是 ADS8319**（16 bit，3 条 SPI × 8 片菊花链 = 24 通道）。
- `Drivers/BSP/ADS8922b/ads8922b.c` **未加入工程**，且它 `#include "./BSP/DMA_LIST/dma_list.h"`、`./BSP/DMA/dma.h` 这两个目录在仓库里并不存在，属于历史遗留/不可编译代码；其中 `spi_rx_buffer`/`current_rx_buffer` 等符号与 `ads8319.c` **重名**（若被加入工程会重复定义）。
- `collector_processor.c` 中的 `adc_write_spi_channels()` 是旧接口，通道公式与现行实现不一致（见 §2.2），当前无人调用。
- `gtim.c` 中的 `gtim_timx_int_init()` 无调用者；`spi.c` 中 `g_spi_dma_tx_handle[3]` 的 DMA 与中断已配置但**从未启动**，TX 实际由 CPU 轮询写 `TXDR`。
- `spi.c` 同时服务 ADC 采集和 SDNAND，职责混合；`gtim.c` 同时包含定时器驱动、采集帧状态机、DMA/SPI 回调、统计计数，职责混合。

### 1.3 运行模型

裸机超级循环（`ida_config.c:1201`），无 RTOS：

```
while(1) {
  t_off 灯闪 / soft_time_periodic_sync
  sd_disk_poll()            // eMMC 异步状态机
  ExternalIO_Process()
  rs485_processor_poll()
  offline_processor()       // 离线计划 + 录盘（每轮最多写 1 帧）
  SWR_PopFrame → on_frame() // USB 命令处理
  USB_Display_All()         // 在线模式：只要采集在跑就尝试推一帧
  IdaProcessor()
}
```

中断层次：

| 中断 | 优先级 | 作用 |
|------|--------|------|
| SysTick | 0 | HAL 时基（可抢占采集中断） |
| TIM2 (GTIM) | 1 | 采集节拍：CONVST、启动 3 路 SPI DMA、Polling 整帧采集 |
| GPDMA1 Ch1/3/5 (SPI RX) | 2 | DMA 完成 → 取数 → 写环形缓冲 |
| GPDMA1 Ch2/4/6 (SPI TX)、SPI1/2/4 | 3 | 已使能但基本不用 |
| OTG_HS | 10 | USB |

### 1.4 内存布局

| 内存池 | 位置 | 用途 |
|--------|------|------|
| `SRAMIN` | AXI SRAM 0x24000000，可用约 401 KB | 24 个环形缓冲：`24 × 8192 B = 192 KB`（`ADC_CB_SIZE_PER_CH = 256×2×16`），环形缓冲控制块 |
| `SRAMEX` | XSPI2 HyperRAM 8 MB | `g_tx_packet`（≈12.5 KB）、`g_user_data`（`struct UserData` ≈12.4 KB）、SWR 帧队列 `frame_copy`、FATFS 写缓存 64 KB、文件列表 128 KB |
| `SRAM12` / DTCM / ITCM | 内部 | 其他 |

关键点：**每帧 12 KB 的 `cb_read` 目标（`g_user_data`）和打包目标（`g_tx_packet`）都在 HyperRAM**，在线模式 100 帧/s 时仅这两次搬运就有 ~2.4 MB/s 的跨 XSPI 流量；而采集中断用的 `spi_rx_buffer`、`g_adc_buf` 在内部 SRAM。

### 1.5 时钟与外设（影响时序结论）

`sys_stm32_clock_init(300, 6, 2)`：HSE 24 MHz → PLL1 VCO 1200 MHz → SYSCLK 600 MHz，HCLK 300 MHz，APB1 150 MHz（定时器 ×2 = **TIM2 300 MHz**）。
- SPI1：PLL1Q = 240 MHz，`spi_init` 预分频 8 → **30 MHz**
- SPI2（代码里是 SPI2）：PLL1Q = 240 MHz → **30 MHz**
- SPI3（代码里是 SPI4）：PLL2Q = 100 MHz，`spi_init` 预分频已由 8 改为 4 → **25 MHz**（原 12.5 MHz）
- SPI 配置：Master、2-Line、8 bit、CPOL=0、CPHA=2EDGE、NSS 软件、MSB。

---

## 2. SPI DMA 采集链路

### 2.1 端到端数据流

```
TIM2 更新中断 (fs ≤ 25.6 kHz, 优先级1)
  │  gtim_rebuild_write_map_if_needed()          掩码/数量变化时重建 ch 映射表
  │  ads8319_start_convst()                      CONVST↑ + 900 次 __NOP 忙等
  │  for spi in 0..2:
  │     spi_read_write_dma_start(spi, tx=spi_tx_buffer, rx=&spi_rx_buffer[spi][0], bytes=2*adc_cnt)
  │        ├─ clean tx(16B) / invalidate rx(32B对齐)
  │        ├─ spi_finish_rx_dma_only()           关 SPI、清 DMAEN、drain FIFO、清所有标志
  │        ├─ HAL_DMA_Start_IT(hdmarx, &RXDR, rx, size)   Normal 模式，逐帧重装
  │        └─ TSIZE=size; RXDMAEN=1; SPI ENABLE; CSTART=1
  │           for i in 0..size-1: 等 TXP → 写 TXDR(0xFF)   ← CPU 轮询灌 TX FIFO
  ▼
GPDMA1 Ch1/3/5 传输完成中断 (优先级2)
  └─ HAL_DMA_IRQHandler → spi_rx_dma_cplt_callback()
       ├─ 自旋等 TXC(≤2048 次)
       ├─ 读 SR 收集 OVR/UDR/FRE/MODF；drain RX FIFO
       ├─ spi_finish_rx_dma_only()              关中断、清 DMAEN、关 SPI
       └─ HAL_SPI_TxRxCpltCallback()
            ├─ invalidate 32B 对齐的 rx 行
            ├─ gtim_copy_rx_to_adc_buf()        16 bit 大端拼装到 g_adc_buf[spi][0..7]
            └─ 当 done_mask == pending_mask:
                 gtim_finish_frame_from_isr()
                   ├─ CONVST↓
                   └─ for 每条使能通道: cb_write(g_cb_ch[ch], &g_adc_buf[spi][pos], 2)
  ▼
主循环（线程上下文）
  USB_Display_Reply(): 检查所有使能通道 cb_size ≥ 512 → 每通道 cb_read 512B
                       → pack_data() memcpy 到 g_tx_packet → usbd_cdc_transmit()
  或 OfflineDatasRecord(): 每通道 cb_read 512B → cache_write → FATFS
```

### 2.2 通道映射

现行实现（`gtim.c:44-75`、`usb_processor.c:1806-1809`、`offline_processor.c:371-374`）：

```
spi_idx = ch % 3        (0..2)
adc_pos = ch / 3        (0..7)      → 第 adc_pos 个子板上的第 spi_idx 路
g_spi_adc_cnt[spi] = max(adc_pos)+1 → 读取 0..max 的全部位置（含未使能位）
写回：ch = pos * 3 + spi
```

而 `collector_processor.c:47-59` 的 `adc_write_spi_channels()` 用的是 `ch = spi_idx*8 + adc`，`docs/board_channel_mapping.md:35` 也写成了 `spi_idx×8+adc_pos`。三处不一致，只有 `pos*3+spi` 是实际生效的。

### 2.3 采样率与模式选择

- `AdcCollectorMatchSampleRate()`（`collector_processor.c:129-158`）：只接受 `g_ida_ch_rate[]` 表中**精确存在**的值；若 `requested > 25600 && enabled_ch_cnt > 3` 直接拒绝。注意循环中 `candidate > requested` 即 `break`，非表内值必然返回 0。
- `AdcCollectorSelectMode()`：`rate > 25600` → Polling，否则 DMA。与通道数无关。
- `CfgAdcSampleRate()`（`collector_processor.c:61-127`）：以 300 MHz 为基准，暴力枚举 `arr=9..65535` 和 `psc±1` 取误差最小；`arr` 被限制为 16 bit（TIM2 实际是 32 位计数器）。配置完成后写入 TIM2 ARR/PSC，并复位全部统计量。
- 帧周期：25.6 kHz → 39.06 µs；51.2 kHz → 19.5 µs；102.4 kHz → 9.77 µs。

### 2.4 一帧 DMA 的完整过程（关键细节）

1. **节拍中断**：`g_dma_busy` 为 1 则 `g_isr_overrun_count++` 直接丢帧返回（不启动转换、无对外告警）。否则置 busy、清 `pending/done` 掩码。
2. **CONVST 与转换等待**：`ads8319_start_convst()` 拉高 CONVST 后执行 900 次 `__NOP()` 循环（编译后约 2700~3600 周期 ≈ 4.5~6 µs @600 MHz）。
3. **逐路启动 DMA**：`bytes = (adc_cnt*16+7)/8 = 2*adc_cnt`（最多 16 B）。每路都完整走一遍 `spi_finish_rx_dma_only()` + `HAL_DMA_Start_IT()` + 重配 TSIZE/CSTART + CPU 轮询写 TX FIFO。
4. **DMA 完成回调**（在 GPDMA 通道 ISR 里）：等 TXC → drain FIFO → 再次 `spi_finish_rx_dma_only()` → 失效 cache → 拼 16 位 → 若是最后一路则 `CONVST↓` 并把 24 个通道各 `cb_write` 2 字节。
5. **异常路径**：启动失败或 `HAL_SPI_ErrorCallback` → `gtim_abort_frame_from_isr()`：对 pending 的每路 `spi_dma_stop()`（`HAL_SPI_DMAStop` 在本版 HAL 中是**空实现**，实际只执行 `spi_finish_rx_dma_only()`，不会中止 GPDMA 通道，见 §3 P0-2），`CONVST↓`，`g_dma_fail_streak++`。`g_dma_fail_streak` 没有任何地方消费。
6. **统计量**：`g_gtim_it_counts / g_isr_overrun_count / g_dma_*_count / g_dma_fail_streak` 等只写不读，未通过协议上报。

### 2.5 Polling 路径（> 25.6 kHz，≤3 通道）

`HAL_TIM_PeriodElapsedCallback` → `gtim_collect_frame_polling()`（`gtim.c:108-137`）**整个流程都在 TIM2 ISR 中**：

```
CONVST↑ → 1100×NOP → for spi: ads8319_read_daisy_chain_fast() → spi_read_write_halfword_fast()
                    → CONVST↓ → for 每条使能通道 cb_write()
```

`spi_read_write_halfword_fast()`（`spi.c:330-392`）的操作序列是：改 DSIZE=16 bit → 使能 SPI → MBR 改为 `/4` → 逐 word 等 TXP 写 TXDR、等 RXP 读 RXDR → 等 EOT → 恢复 DSIZE=8 bit。**其中没有写 `CR2.TSIZE`，也没有置 `CR1.CSTART`**（全仓库只有 `spi_read_write_byte_fast` 和 `spi_start_rx_dma_only` 写了这两项）。按 H7 SPI v2 的工作方式，不置 CSTART 传输不会启动，于是每个 word 都会在 RXP 自旋 1000 次后超时 `break`，随后 EOT 自旋 1000 次。此外 `MBR` 改成 `/4` 后**没有恢复**，下一次回到 DMA 模式时 SPI1/SPI2 会变成 60 MHz、SPI4 变 25 MHz。

### 2.6 消费者

- **在线**：`USB_Display_All()` 在每个主循环都调用 `USB_Display_Reply()`；后者先对每个使能通道检查 `cb_size ≥ 512`，全部满足才每通道 `cb_read(512)` 到 `g_user_data->send_frame[n]`，再 `pack_data()` 把整包 12.3 KB `memcpy` 到 `g_tx_packet`，最后 `usbd_cdc_transmit()`。注意 `USB_Display_Reply` **同时**被注册为 `DVSARM_DISPNEXT` 命令处理器（`usb_processor.c:133`），若上位机也发 DISPNEXT，会出现一次命令触发 + 主循环各发一帧的重复路径。
- **离线**：`OfflineDatasRecord()` 每轮主循环写一帧：24 通道 ×（帧头 + 512 B）经 64 KB 写缓存落盘，按 4 MB 或停止时 `f_sync`。
- **USB 发送**：`usbd_cdc_transmit()` 用单一 `g_usbd_cdc_tx_done` 标志 + `while(!done && --timeout) delay_ms(1)` 阻塞等待，超时（200）直接丢弃本次发送；`usb_printf` 复用同一标志与静态缓冲，流式传输期间任何打印都可能与数据帧互相顶掉。

### 2.7 时序预算（估算，25.6 kHz / 24 通道 / 39.06 µs 帧周期）

| 阶段 | 估算耗时 | 说明 |
|------|----------|------|
| CONVST 忙等 900 NOP | ~4.5–6 µs | 在 TIM2 ISR 内 |
| 3 × `spi_read_write_dma_start` | ~6–12 µs | HAL_DMA_Start_IT、cache 操作、SPI 重配、灌 TX FIFO |
| SPI 移位（最长一路） | 10.24 µs (SPI4 16B@12.5M) | 与 CPU 并行；SPI1/2 为 4.3 µs |
| 3 × DMA 完成 ISR | ~3–6 µs | 含 TXC 自旋、drain、关 SPI、cache 失效、拼装 |
| 末路回调内 24 × `cb_write` | ~2–4 µs | 含 `%` 整数除法与 memcpy 调用 |
| **合计占用 CPU** | **约 18–28 µs / 39 µs（≈50–70 %）** | 主循环仅剩约 30–50 %，且被 SysTick(优先级0) 打断 |

这解释了为什么 DMA 模式上限停在 25.6 kHz、更高采样率改走 Polling。

---

## 3. 问题清单

### P0 — 功能/正确性

| # | 位置 | 问题 | 影响 |
|---|------|------|------|
| 1 | `spi.c:330-392` | `spi_read_write_halfword_fast` 未写 `TSIZE`、未置 `CSTART`；且不恢复 `MBR` | Polling 模式（>25.6 kHz）实际不发起传输，靠超时返回；ISR 被 2×1000 次自旋拖长（3 路约 10 µs+），102.4 kHz（9.77 µs 周期）下必然过载；切回 DMA 模式后 SPI 时钟变为 /4 |
| 2 | `spi.c:249-258` + `stm32h7rsxx_hal_spi.c:2776-2782` | `spi_dma_stop()` 依赖的 `HAL_SPI_DMAStop()` 在本版 H7RS HAL 中是**未实现的空桩**（只置 `ErrorCode |= NOT_SUPPORTED` 并返回 `HAL_ERROR`），不会停 SPI、更不会 `HAL_DMA_Abort`；`gtim_abort_frame_from_isr()` 与 `gtim_timx_stop()` 都走它 | 中止时 GPDMA 通道仍使能且 `hdma->State == HAL_DMA_STATE_BUSY`（SPI 已关、RX 请求不再来，通道永远不会完成）。下一帧 `HAL_DMA_Start_IT()` 见 `State != READY` 直接返回 `HAL_ERROR`（`hal_dma.c:656-696`）→ `spi_start_rx_dma_only` 失败 → `gtim` 每帧 abort → **采集永久起不来，只能复位**。触发条件：任意 DMA/SPI 错误回调、启动失败，或运行中停采/重配时恰好有帧在途 |
| 3 | `CircularBuffer.c:93-202` | 单生产者(ISR)/单消费者(主循环)共享 `size`、`read_pos`：`cb->size += len` 与 `cb->size -= read_len` 是非原子读改写；溢出分支里**写者还会改 `read_pos`**（L131-141） | 丢更新导致 `size` 漂移（假就绪/永久饥饿）、`read_pos` 被双方同时改导致读指针错乱、整块数据错位 |
| 4 | `gtim.c:391-401` | `gtim_timx_stop()` 在主循环上下文直接调用 `gtim_abort_frame_from_isr()` → `spi_dma_stop()/spi_finish_rx_dma_only()`，未关中断 | 与正在执行的 DMA 完成 ISR 竞争 HAL 状态与 SPI/DMA 寄存器；停采/重配瞬间偶发状态机卡死 |
| 5 | `gtim.c:247-251` | 上一帧未完成时静默丢帧，仅 `g_isr_overrun_count++` | 数据缺口不可见；`g_cb_overflow_cnt` 也是只定义未累加（累加代码被注释） |
| 6 | `ads8319.c:10-11` + `gtim.c:82-95` | `spi_rx_buffer[3][16]` 每行 16 B，SPI0 与 SPI1 共用同一条 32 B cache line；按 32 B 向下/向上取整做 invalidate | 伪共享：任一路失效都会把另一路刚被 CPU 读入的行整行丢弃，增加 XSPI/AXI 重取；当前只读不写侥幸不出错，但极其脆弱 |

### P1 — 性能/实时性

| # | 位置 | 问题 |
|---|------|------|
| 7 | `gtim.c` 全体 | 数据面全在 ISR：CONVST 忙等、HAL DMA 启动、cache 失效、字节拼装、24 次 `cb_write`（含 `% capacity` 整数除法与 memcpy 调用） |
| 8 | `spi.c:557-567, 628-711` | 每帧每路都"关 SPI→drain FIFO→清全部标志→重新使能→CSTART"，外加 `HAL_DMA_Start_IT`（内部 disable/清标志/写寄存器/开中断）；TX 缓冲每次 clean cache，但内容恒 0 |
| 9 | `usb_protocol.c:62, 86` + `usbd_cdc_if.c:232-240` | 每帧整包 12.3 KB 二次 memcpy（HyperRAM→HyperRAM）；`usbd_cdc_transmit` 用 `delay_ms(1)` 轮询等待上一包完成，超时静默丢帧；`usb_printf` 与数据帧共用 TX 标志与缓冲 |
| 10 | `usb_processor.c:2095-2173` | 同一函数既是 `DVSARM_DISPNEXT` 处理器又被主循环无条件调用，存在重复出帧/半包竞争可能；`g_user_data` 分配未判空（L612） |
| 11 | `ida_config.c:1175-1180` | `g_tx_packet`、`g_user_data`、`frame_copy` 都在 HyperRAM，而 AXI SRAM 尚有 ~200 KB 余量 |
| 12 | `spi.c:102-213, 469-492` | TX DMA 通道与中断全部配置并使能但从未使用；SPI 中断也未使用 |
| 13 | `collector_processor.c:129-158` | 只接受表内精确采样率；`>25600 && ch>3` 的硬门槛使 24 通道 51.2 kHz 被拒（与历史提交记录矛盾）；`ADC_SAMPLE_RATE` 宏值与注释不符 |

### P2 — 结构与可维护性

| # | 问题 |
|---|------|
| 14 | 通道映射公式三处不一致（`gtim.c` 生效，`collector_processor.c`、`docs` 错误） |
| 15 | `ads8922b.c` 未编译且引用不存在的头文件、与 `ads8319.c` 符号重名；`adc_write_spi_channels`、`gtim_timx_int_init`、`collect_cb_free_all`(空) 为死代码 |
| 16 | `usb_processor.c` 3269 行、`spi.c` 兼管 ADC 与 SDNAND、`gtim.c` 混合定时器/采集/回调/统计 |
| 17 | 统计量只写不读，无任何自检/上报通道；`g_dma_fail_streak` 无恢复策略 |

---

## 4. 优化方向

### 阶段一：先修正确性（改动小、收益确定）

1. **修 Polling 或砍掉 Polling**
   - 最小修复：`spi_read_write_halfword_fast` 中补 `MODIFY_REG(CR2, TSIZE, size)`、`SET_BIT(CR1, CSTART)`，先清 `EOTC/TXTFC`；循环结束后确认 `EOT`；恢复 `MBR` 与 `DSIZE`；更新 `hspi->State`。或在 Polling 入口直接调用已验证的 `spi_read_write_byte_fast` 两字节版本。
   - 更推荐：把 DMA 模式上限提上去（见阶段二），**只保留一条采集路径**，删除 Polling。
2. **修 `spi_dma_stop()` 的"假中止"**：把 `HAL_SPI_DMAStop()` 换成真正实现的 `HAL_SPI_Abort()`（`stm32h7rsxx_hal_spi.c:2461`，内部会 `HAL_DMA_Abort`），或在 `spi_dma_stop()` 里显式 `HAL_DMA_Abort(hspi->hdmarx)` 后再 `spi_finish_rx_dma_only()`；ISR 路径里避免调用带自旋的 `HAL_SPI_Abort`，可先关 SPI、清 `RXDMAEN`，再直接复位通道（`CCR |= RESET` 并清标志、`hdma->State = READY`）。
3. **环形缓冲改为无锁 SPSC**
   - 容量固定为 2 的幂（8192 已满足），用 `uint32_t head, tail` 单调递增计数替代 `size/read_pos/write_pos`，下标用 `& (capacity-1)`，去掉 `%` 除法；
   - 写者只改 `head`，读者只改 `tail`，`__DMB()` 保证顺序；满判定 `(head - tail) >= capacity`；
   - 溢出时**写者不得移动读指针**（改为丢新数据并计数，或让读者按缺口补齐），把 `g_cb_overflow_cnt` 真正累加。
4. **停采/重配加临界区**：`gtim_timx_stop()`、`gtim_abort_frame_from_isr()` 在线程上下文调用时用 `__disable_irq()/__enable_irq()`（保存 PRIMASK）包住；`gtim_timx_cfg()` 同理。
5. **缓存行对齐**：`spi_rx_buffer` 行跨度改为 32 B（`unsigned char spi_rx_buffer[3][32] __attribute__((aligned(32)))`），或把整个缓冲放进 MPU non-cacheable 区域，彻底去掉逐帧 invalidate。
6. **暴露健康状态**：新增一个只读调试命令返回 `it_counts / overrun / abort / start_fail / error / overflow / cb 水位`；`fail_streak` 超阈值自动停采并置 `err_flag`。

### 阶段二：把 ISR 做"薄"，把数据面移到主循环

目标：TIM2 ISR 只做"发脉冲 + 启动 DMA"，DMA ISR 只做"记录完成"，其余全部在主循环完成。

```
[ISR  TIM2]  CONVST↑(可用定时器通道硬件产生) → 3×直接写 GPDMA 寄存器启动 → 返回   (~2-3 µs)
[ISR  DMA ]  更新 frame_ready 计数 / 置标志（或半传输/全传输各一次）              (~0.5 µs)
[主循环]      从每路 raw 帧环取帧 → 解交织/转置 → 写入通道块或直接组 USB 帧
```

具体做法：

7. **每路一个原始帧环（或 N 帧双缓冲）**：DMA 目标改为 `spi_raw[spi][frame_slot][16]`，用 GPDMA 循环/链表模式一次装 N 帧；ISR 只负责在帧边界重装或切槽。不再在 ISR 里做 `cb_write`。
8. **数据布局端到端保持"按 SPI 交织"**，只在最终消费时转置：
   - USB 帧要求 `send_frame[ch][256]`，可在主循环按 256 帧一批做一次 `for ch: for n` 的转置（可用 32 位读写，8 通道一次展开），比每 2 字节调一次 `cb_write` 高效得多；
   - 离线录盘同理，按块转置后整块写。
9. **精简每帧软件**：
   - 帧间保持 SPI 使能，只清 `EOT/OVR/UDR` 标志，不再每帧 `spi_finish_rx_dma_only()`；
   - 直接操作 GPDMA：`CxBR1`/`CxSAR`/`CxDAR`/`CxBNDTR` 写好后只置 `CxCR.EN`，替代 `HAL_DMA_Start_IT`；
   - `spi_tx_buffer` 在初始化时 clean 一次即可；
   - 去掉 `TXC` 自旋与 RX FIFO drain（DMA 已按 TSIZE 取满）；
   - 取消从未使用的 TX DMA 通道与中断使能。
10. **去掉 NOP 忙等**：用 DWT 周期计数器或实测固定延时；若 ADS8319 时序允许"转换期间同时移出上一次数据"的流水方式，可完全省去转换等待并消除转换时间对帧周期的占用（需对照器件手册确认 t_conv / SCLK 约束）。
11. **USB 零拷贝与发送队列**：
    - 在 `g_user_data` 头部预留协议头空间，`pack_data` 直接原地写头、不再整包 memcpy；
    - 发送改为"环形队列 + 完成回调释放"，主循环入队不阻塞；队列满时丢最旧帧并计数，而不是 `delay_ms(1)` 等待；
    - 流式传输期间禁用 `usb_printf` 或给它独立缓冲/队列。
12. **内存放置**：把 `g_user_data`、`g_tx_packet`（或合并为一个 12.5 KB 缓冲）、`frame_copy` 移到 AXI SRAM（192 KB 环形缓冲之后仍有余量），消除 100 帧/s × 2 次的 HyperRAM 搬运；环形缓冲若改为每路 raw 帧环，总占用还可下降。
13. **解除采样率上限**：ISR 压缩到 2–3 µs 后，25.6 kHz/24 ch（39 µs）余量充足，可支持 51.2 kHz/24 ch（19.5 µs）；3 通道 102.4 kHz（9.77 µs）也可走同一 DMA 路径。同时把 `AdcCollectorMatchSampleRate` 的"仅精确表值"改为"取不超过请求值的最大支持档"，或明确返回实际档位给上位机。

### 阶段三：结构整理

14. 拆模块：`spi_bus.c`（总线初始化/DMA/寄存器级收发）、`ads8319.c`（器件时序与解帧）、`adc_acq.c`（TIM2、帧状态机、统计）、`sample_stream.c`（帧环、转置、通道块）、`usb_tx.c`（打包与发送队列）。`gtim.c` 只保留 TIM2 基础配置。
15. 通道映射收敛为头文件内联函数 `adc_ch_to_hw(ch, &spi, &pos)`，`gtim.c`/`usb_processor.c`/`offline_processor.c` 共用；同步修正 `docs/board_channel_mapping.md:35`。
16. 删除 `ads8922b.c`（或移出 BSP）、`adc_write_spi_channels`、`gtim_timx_int_init`、空 `collect_cb_free_all`、`ADC_SAMPLE_RATE` 等死代码/误导宏。
17. 建立量化验证手段：用现有 `lib_dwt` 记录 TIM2 ISR、DMA ISR 的周期数并取最大/均值，配合 overrun/overflow 计数做回归；每次改动对比 24 ch @25.6 k 与 3 ch @102.4 k 两个工况的丢帧率与 CPU 占用。

---

## 5. 建议的落地顺序

| 顺序 | 事项 | 预期收益 |
|------|------|----------|
| 1 | 修 Polling 的 TSIZE/CSTART + 恢复 MBR/DSIZE；`spi_dma_stop()` 改用真正会中止 DMA 的 `HAL_SPI_Abort`/`HAL_DMA_Abort` | 消除 >25.6 kHz 的确定性错误与"假中止"造成的 DMA 通道永久 BUSY |
| 2 | 环形缓冲 SPSC 化 + 溢出计数；停采临界区 | 消除偶发数据错位/卡死 |
| 3 | `spi_rx_buffer` 32 B 对齐（或 non-cacheable） | 去掉伪共享隐患 |
| 4 | 每帧精简：不关 SPI、去 drain/TXC 自旋、直接写 GPDMA、缓存 tx 只清一次 | ISR 占用约减半 |
| 5 | 解交织/`cb_write` 移出 ISR（raw 帧环 + 主循环转置） | 释放 30%+ CPU，为提采样率铺路 |
| 6 | USB 零拷贝 + 非阻塞发送队列 + 缓冲移到 AXI SRAM | 降低主循环阻塞与丢帧 |
| 7 | 提高 DMA 上限、删除 Polling 路径、暴露健康计数 | 单一采集路径，更高采样率，可观测 |
| 8 | 模块拆分与文档修正 | 后续维护成本 |

---

## 6. 附：修复/精简后 DMA 模式的采样率上限评估

结论：**25.6 kHz 不是硬件上限，而是 `ADC_DMA_MAX_RATE` 这个软件常量按当时 ISR 开销定下的经验值**。把 ISR 做薄之后，高于 25.6 kHz 完全可以继续用 DMA（而且应当只保留 DMA 一条路径，删除 Polling）。真正决定上限的是三个硬约束：

1. **帧内 CPU 占用**：精简后 TIM2 ISR + 3 个 DMA 完成回调应控制在 2–5 µs；
2. **硬件帧下限**：`CONVST 等待(t_conv) + max(三路 SPI 移位时间)`，其中 ADS8319 手册给出 SCLK 最高 50 MHz、单器件 500 kSPS；
3. **消费端吞吐**：每采样 2 B，USB CDC 实测约 4.25 MB/s → 聚合采样率上限约 2.1 MS/s；离线录盘受 eMMC 写速与每通道帧头开销限制，需实测。

当前时钟下各总线移位时间（每帧字节数 = 2 × 该总线 adc_cnt）：

| 每总线 ADC 数 | 字节/路 | SPI1/SPI2 @30 MHz | SPI4 @12.5 MHz | SPI4 提到 25 MHz |
|---|---|---|---|---|
| 1 | 2 | 0.53 µs | 1.28 µs | 0.64 µs |
| 4 | 8 | 2.13 µs | 5.12 µs | 2.56 µs |
| 8 | 16 | 4.27 µs | 10.24 µs | 5.12 µs |

典型工况评估（假设 ISR 已精简、转换等待已精确到 ~1.5 µs 或采用流水读取）：

| 工况 | 帧周期 | 硬件下限（现状时钟） | 精简后 CPU | USB 带宽 | 结论 |
|---|---|---|---|---|---|
| 3 ch @ 102.4 kHz | 9.77 µs | ~1.3 + 1.5 µs | 2–3 µs | 0.61 MB/s | **可行**（当前 ISR 约 12 µs 偏紧，精简后稳） |
| 12 ch @ 102.4 kHz | 9.77 µs | 5.12 + 1.5 = 6.6 µs | 2–3 µs | 2.46 MB/s | 现状时钟可行但余量小；SPI4 提到 25 MHz 更稳 |
| 24 ch @ 32.768 kHz | 30.5 µs | 10.24 + 1.5 = 11.7 µs | 3–5 µs | 1.57 MB/s | **可行**（现状 ISR 18–28 µs 已接近临界） |
| 24 ch @ 51.2 kHz | 19.5 µs | 10.24 + 1.5 = 11.7 µs | 3–5 µs | 2.46 MB/s（约 58 %） | **可行**，前提：ISR 精简 + USB 零拷贝/非阻塞发送 |
| 24 ch @ 65.536 kHz | 15.3 µs | 10.24 + 1.5 = 11.7 µs（余量仅 3.6 µs） | 3–5 µs | 3.15 MB/s（约 74 %） | 偏紧：建议 SPI4 提频或转换/读取流水化 |
| 24 ch @ 102.4 kHz | 9.77 µs | 10.24 µs 已超周期 | — | 4.92 MB/s > 4.25 MB/s | **不可行**（SPI4 时钟 + USB 双重超限）；SPI4 提频且改离线录盘才有讨论空间 |

使能 DMA 模式高于 25.6 kHz 需要同步改的三处：

- `collector_processor.h:32` `ADC_DMA_MAX_RATE` 不再作为模式开关；
- `AdcCollectorSelectMode()` 改为"始终 DMA"，或按 `1/fs > (t_conv + 移位时间 + 安全余量)` 动态判定；
- `AdcCollectorMatchSampleRate()` 里 `requested > ADC_DMA_MAX_RATE && enabled_ch_cnt > ADC_POLL_MAX_CHANNELS` 的硬门槛改为按上述帧预算与带宽预算判定，并把实际可用档位返回给上位机。

### 6.1 仅采集 3 个通道时的上限（DMA 精简后）

3 通道走 DMA 后，移位时间不再是瓶颈（2 B/路 @12.5 MHz 仅 1.28 µs），瓶颈变成**每帧固定开销**（ISR 入口 + CONVST 等待 + 3 次 DMA 重启）和**通道在菊花链中的位置**。

注意 `g_spi_adc_cnt[spi] = max(adc_pos) + 1`：菊花链必须把该总线到最高位置的全部器件都移出，所以 3 个通道的实际读取长度取决于最高的 `adc_pos`：

| 3 通道放置（最高 adc_pos） | 该总线读取 | 最长移位（SPI4@12.5 MHz） | 帧链（等待 1.5 + 启动 1.5 + 移位） | 可达帧率（估算） | SPI4 提到 25 MHz 后 |
|---|---|---|---|---|---|
| pos=0（如 ch 0/1/2，每总线 1 片） | 2 B | 1.28 µs | ~4.3 µs | ~200 kHz（受 ISR 约束） | ~270 kHz |
| pos≤3（如 ch 0/4/8） | 8 B | 5.12 µs | ~8.1 µs | ~115 kHz | ~175 kHz |
| pos=7（如 ch 0/1/23） | 16 B | 10.24 µs | ~13.2 µs | ~73 kHz | ~120 kHz |

补充约束：
- **CPU/ISR**：精简后每帧 3–4 µs，帧率 >200 kHz 时 ISR 占比接近 80 %，需再去掉 CONVST 等待（转换/读取流水或定时器硬件触发）才谈得上 250 kHz 以上；
- **ADC 本体**：ADS8319 单器件上限 500 kSPS，3 通道 @500 kHz 时 USB 仅 3 MB/s，仍在 4.25 MB/s 以内；
- **定时器精度**（TIM2 300 MHz）：102.4 kHz 为 107 ppm，131.072 kHz 84 ppm，204.8 kHz 107 ppm，256 kHz 105 ppm；200 kHz / 250 kHz / 500 kHz 可整除；
- **USB 帧率**：`BLOCK_LEN=256`，200 kHz 时约 781 帧/s、每帧 1.6 KB，需非阻塞发送队列；
- `g_ida_ch_rate[]` 中被注释的 131072 / 204800 / 256000 三档，可在 SPI4 提频与流水化后对 3 通道逐步放开。

结论：3 通道场景下 **102.4 kHz 可稳定使用**，实用上限约 **150–200 kHz**（依赖是否消除 CONVST 等待）；>250 kHz 需把 CONVST 与 DMA 启动进一步硬件化。

---

## 7. 已实施的优化（DMA 精简 + 超限自动回退 Polling）

### 7.1 DMA 路径精简（`spi.c` / `gtim.c`）

| 改动 | 位置 | 效果 |
|---|---|---|
| 用直接写 GPDMA 寄存器装载替代 `HAL_DMA_Start_IT` | `spi_dma_arm_rx/arm_tx` | 去掉 HAL 锁、状态检查与逐项配置，帧内 3 路并发启动 |
| **TX 改用 GPDMA 发送**（占位缓冲 0x00） | `spi_dma_arm_tx` + `TXDMAEN` | 去掉 ISR 内 16 字节 TXP 推送循环；SPI4 是 limited 实例（TX FIFO 仅 8B），原方式在 12.5MHz 下会于 ISR 忙等约 5µs |
| 帧间不再全套 teardown | `spi_rx_frame_done` | 正常完成只清 `RXDMAEN/TXDMAEN` 与标志，保留 SPE，仅改写 TSIZE 时短暂关/开 SPE |
| 移除启动前的 RX cache 失效 | `spi_read_write_dma_start` | 每帧少 3 次 cache 失效，仅在 DMA 完成后按 32B 行失效一次 |
| `spi_rx_buffer` 行宽改为 32B 对齐 | `ads8319.h/.c`、`gtim.c` | 消除 SPI0/SPI1 共用 cache line 的伪共享 |
| 精简 GPDMA 通道中断 | `spi_rx_dma_irq_handler` | 跳过 `HAL_DMA_IRQHandler` 全局标志/多分支判断，只处理 TC 与错误标志 |
| **修正中止路径** | `spi_dma_stop` / `spi_dma_abort_channel` | 替换空桩 `HAL_SPI_DMAStop`，显式复位 TX/RX 通道并恢复 SPI 句柄 READY（原实现通道停在 BUSY 后永久失败） |
| 停采/重配加临界区 | `gtim_timx_stop` | 关中断后中止在途帧，避免与 DMA ISR 竞争 |
| 帧卡死看门狗 | TIM2 ISR | 连续 2 个节拍 DMA 未完成则强制 abort，避免 TX 通道错误无中断导致永久卡死 |
| `__REV16` 字节交换 | `gtim_copy_rx_to_adc_buf` | 半字读取后单指令交换 |
| 环形缓冲改 SPSC 无锁 | `CircularBuffer.c/.h` | `head/tail` 单写单读、2 的幂掩码、溢出丢新并累加 `g_cb_overflow_cnt` |
| CONVST 等待改 DWT 精确 3µs | `ads8319_start_convst` | 原 900 次 NOP 约 4.5–6µs；ADS8319 为 500kSPS 器件（t_conv<2µs），3µs 留足余量，宏 `ADS8319_CONV_WAIT_NS` 可调 |
| 修正 `spi_read_write_halfword_fast` | `spi.c` | 补 TSIZE/CSTART、DSIZE 在 SPE=0 下切换、不再改 MBR |

### 7.2 动态 DMA 极限与 Polling 回退（`collector_processor.c`）

模式不再由固定常量 `ADC_DMA_MAX_RATE` 决定，而是按当前通道布局计算帧时间预算：

```
period_ns   = 1e9 / rate
dma_need    = ADS8319_CONV_WAIT_NS + max(各总线移位时间) + ADC_DMA_FIXED_NS(1800)
poll_need   = ADS8319_CONV_WAIT_NS + Σ(各总线移位时间 + 200) + ADC_POLL_FIXED_NS(800)
判定：period * 5 >= need * 6 视为预算内（约 20% 余量）
```

- `AdcCollectorMatchSampleRate()`：`dma_ok || poll_ok` 才接受，否则打印预算并拒绝；
- `AdcCollectorSelectMode()`：**DMA 预算内优先走 DMA；超出 DMA 极限且通道数 ≤3 且 Polling 预算内 → 回退 Polling**；两者都超出则拒绝；
- 每次配置打印 `[CollectCfg] budget: period/dma_need/poll_need/模式`，便于现场核对；
- `g_ida_ch_rate[]` 放开 131072 Hz（3 通道）：每总线 1 片时走 DMA，同一总线 3 片（如 ch0/3/6）时超出 DMA 极限、自动回退 Polling。

当前参数下典型判定（SPI1/2=30MHz、SPI4=25MHz，SPI4 已由 /8 改为 /4）：

| 配置 | 周期 | dma_need | 判定 |
|---|---|---|---|
| 24ch（8/8/8）@25.6k | 39.06µs | 9.92µs | DMA |
| 24ch @51.2k | 19.53µs | 9.92µs | DMA（余量约 39%） |
| 24ch @65.536k | 15.26µs | 9.92µs | DMA |
| 24ch @102.4k | 9.77µs | 9.92µs | 拒绝 |
| 12ch（4/4/4）@102.4k | 9.77µs | 7.36µs | DMA |
| 6ch（2/2/2）@131.072k | 7.63µs | 6.08µs | DMA |
| 3ch 每总线 1 片 @131.072k | 7.63µs | 5.44µs | DMA（原实现走 Polling） |
| 3ch 同总线（ch0/3/6）@131.072k | 7.63µs | 6.40µs（poll 5.60µs） | 超 DMA 极限 → **Polling** |
