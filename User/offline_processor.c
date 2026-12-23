#include "offline_processor.h"
#include "ida_config.h"
#include "stdio.h"
#include "./FATFS/exfuns/fattester.h"
#include "./LIBS/lib_usb_protocol/usb_protocol.h"
#include "./LIBS/lib_dwt/lib_dwt_timestamp.h"
#include "usb_processor.h"
#include "collector_processor.h"
#include "./BSP/PCA9554A/pca9554a.h"
#include "./MALLOC/malloc.h"
#include "usb_processor.h"
#include "usbd_cdc_if.h"
#include "./LIBS/lib_file_utils/file_utils.h"
#include "dataType.h"
#include "bridge_config.h"

#define OFFLINE_SCHEDULE_ITEM_MAX 32
typedef enum ScheduleItemRunStatus
{
    STATUS_NO = 0,
    STATUS_ING,
    STATUS_END,
} ScheduleStatus;

float g_offline_sample_rate;

ChannelTableHeader g_offline_chCfgHeader;
ChannelTableElem g_offline_chCfgParam[24]; // 离线通道配置缓存（最多24通道）
DSAGlobalParams g_offline_GlobalParam;
SignalDataSource *g_offline_signal_source;                         // 离线信号数据来源配置缓存（最多24组）
TriggerParamHeaderDSP g_offline_TriggerParamHeader;                // 离线触发参数表头配置缓存
ScheduleParams g_offline_ScheduleParam[OFFLINE_SCHEDULE_ITEM_MAX]; // 离线计划表配置缓存
RECORD_FILE_HEADER g_recorde_file_head;

uint8_t g_schedule_run_status[OFFLINE_SCHEDULE_ITEM_MAX]; // 离线计划表项目执行情况:
                                                          // 0--未执行，1--执行中，2--执行完成

#define NANOSECONDS_PER_SECOND 1e9

static uint32_t record_frame_num = 0;

void OfflineRecordInit(void);
void OfflineRecordDeinit(void);
void SysRunStatusInit(void);
FRESULT f_read_timeout(FIL *fp, void *buff, UINT btr, UINT *br, uint32_t timeout_ms);
static int8_t GetOfflineCfgParam(const char *f_name);
static int8_t CheckOfflineCfgParam(void);
static FRESULT CreatOfflineRecordFile(uint32_t file_num);
static void OfflineDatasRecord(void);
static int delete_files_by_extension(const char *dir_path, const char *keep_exts[], uint32_t timeout_ms);
static uint32_t ScanMaxFileNum(const char *dir_path);
static uint32_t SafeElapsedMs(uint32_t old_tick, uint32_t new_tick);
static uint32_t GetOfflineSampleRate(void);
static void HandleRecordStart(uint8_t idx);
static void HandleRecordEnd(uint8_t idx);
static void HandleAcqStart(uint8_t idx, uint32_t elapsed_seconds);
static void ExecuteScheduleAction(uint8_t idx, uint32_t elapsed_seconds);
static void OfflineModeAbort(const char *reason);

static FRESULT cache_write(FIL *fp, const void *data, uint32_t len);
static FRESULT cache_flush(FIL *fp);
static FRESULT cache_write_direct(FIL *fp, const uint8_t *buf, uint32_t len);

// ===== 写缓冲区（攒够一次性写入 eMMC）=====
// 4KB会导致大量小块写，实时记录吞吐会显著下降。
// 提升到64KB后，进一步减少 FatFs + MMC 事务次数。
#define WRITE_CACHE_SIZE (64 * 1024)
// 记录过程中累计写入达到该阈值后执行一次 f_sync
#define RECORD_SYNC_BYTES (4U * 1024U * 1024U)
// 记录过程中吞吐日志输出间隔（毫秒）
#define RECORD_SPEED_LOG_INTERVAL_MS (5000U)

static uint8_t *s_write_cache;
static uint8_t s_write_cache_pool = SRAMEX;
static uint32_t s_write_cache_pos = 0;
static uint32_t s_record_bytes_since_sync = 0U;

FIL g_offline_record_fil; // 离线记录文件指针

// 如文件中尚未定义，可添加以下宏
#define RECORD_FILE_VERSION 0x12345678U
#define DEFAULT_CHANNEL_COUNT 3U

static uint32_t file_num = 0;

/*
 * 顺序流写优化：
 * - 优先使用 f_write（连续大块写通常吞吐更高）
 * - 若失败，再回退到 f_write_dma_safe（兼容原有路径）
 */
static FRESULT cache_write_direct(FIL *fp, const uint8_t *buf, uint32_t len)
{
    UINT bw = 0U;
    FRESULT res;

    res = f_write(fp, buf, len, &bw);
    if ((res == FR_OK) && (bw == len))
    {
        s_record_bytes_since_sync += len;
        return FR_OK;
    }

    bw = 0U;
    res = f_write_dma_safe(fp, buf, len, &bw);
    if ((res == FR_OK) && (bw == len))
    {
        s_record_bytes_since_sync += len;
        return FR_OK;
    }

    return (res != FR_OK) ? res : FR_DENIED;
}

// 将数据追加到缓冲区，满了就刷盘
static FRESULT cache_write(FIL *fp, const void *data, uint32_t len)
{
    const uint8_t *src = (const uint8_t *)data;

    while (len > 0)
    {
        uint32_t space = WRITE_CACHE_SIZE - s_write_cache_pos;
        uint32_t copy = (len < space) ? len : space;

        memcpy(s_write_cache + s_write_cache_pos, src, copy);
        s_write_cache_pos += copy;
        src += copy;
        len -= copy;

        // 缓冲区满，刷入 eMMC
        if (s_write_cache_pos >= WRITE_CACHE_SIZE)
        {
            FRESULT res = cache_write_direct(fp, s_write_cache, WRITE_CACHE_SIZE);
            if (res != FR_OK)
            {
                return res;
            }
            s_write_cache_pos = 0;
        }
    }
    return FR_OK;
}

// 强制把缓冲区剩余数据刷入 eMMC
static FRESULT cache_flush(FIL *fp)
{
    if (s_write_cache_pos == 0)
        return FR_OK;
    FRESULT res = cache_write_direct(fp, s_write_cache, s_write_cache_pos);
    uint32_t flushed = s_write_cache_pos;
    s_write_cache_pos = 0;
    if (res != FR_OK)
        return res;
    (void)flushed;
    return FR_OK;
}

// 扫描目录获取当前最大文件编号
static uint32_t ScanMaxFileNum(const char *dir_path)
{
    DIR dir;
    FILINFO finfo;
    uint32_t max_num = 0;

    FRESULT res = f_opendir(&dir, dir_path);
    if (res != FR_OK)
    {
        usb_printf("[Record] opendir failed: %s res=%d\r\n", dir_path, res);
        return 0;
    }

    while (1)
    {
        res = f_readdir(&dir, &finfo);
        if (res != FR_OK || finfo.fname[0] == 0)
            break; // 读完或出错

        // 跳过目录
        if (finfo.fattrib & AM_DIR)
            continue;

        // 检查扩展名是否为 .rec
        char *dot = strrchr(finfo.fname, '.');
        if (dot == NULL || strcasecmp(dot, ".rec") != 0)
            continue;

        // 解析文件名中的数字，例如 "00000001.rec" → 1
        uint32_t num = (uint32_t)strtoul(finfo.fname, NULL, 10);
        if (num > max_num)
            max_num = num;
    }

    f_closedir(&dir);

    usb_printf("[Record] ScanMaxFileNum: max=%lu\r\n", max_num);
    return max_num;
}

// 初始化时调用一次
void OfflineRecordInit(void)
{
    g_offline_signal_source = (SignalDataSource *)mymalloc(SRAMEX, sizeof(SignalDataSource) * 24);
    if (!g_offline_signal_source)
    {
        usb_printf("[Record] Failed to allocate memory for signal source\r\n");
        return;
    }

    // 写缓存优先放片内 SRAM12，降低 memcpy 与总线访问开销；
    // 若分配失败，再回退到外部 SRAMEX。
    s_write_cache_pool = SRAM12;
    s_write_cache = (uint8_t *)mymalloc(s_write_cache_pool, WRITE_CACHE_SIZE);
    if (!s_write_cache)
    {
        s_write_cache_pool = SRAMEX;
        s_write_cache = (uint8_t *)mymalloc(s_write_cache_pool, WRITE_CACHE_SIZE);
    }
    if (!s_write_cache)
    {
        usb_printf("[Record] Failed to allocate memory for s_write_cache\r\n");
        return;
    }

    g_offline_mode = 0; // 默认离线模式为待机

    file_num = ScanMaxFileNum("0:/RecordDataFiles");
    usb_printf("[Record] file_num init to %lu, next will be %lu\r\n",
               file_num, file_num + 1);
}

// 释放离线记录资源
void OfflineRecordDeinit(void)
{
    if (g_offline_signal_source)
    {
        myfree(SRAMEX, g_offline_signal_source);
        g_offline_signal_source = NULL;
        usb_printf("[Record] Memory released for signal source\r\n");
    }
    if (s_write_cache)
    {
        myfree(s_write_cache_pool, s_write_cache);
        s_write_cache = NULL;
        s_write_cache_pool = SRAMEX;
    }
}

// 安全的毫秒差计算（防止 uint32_t 溢出）
static uint32_t SafeElapsedMs(uint32_t old_tick, uint32_t new_tick)
{
    if (new_tick >= old_tick)
    {
        return new_tick - old_tick;
    }
    return (UINT32_MAX - old_tick) + new_tick + 1U;
}

// 获取离线采样率
static uint32_t GetOfflineSampleRate(void)
{
    uint32_t rate = 0;
    size_t count = g_ida_ch_rate_count;

    for (size_t i = 0; i < count; i++)
    {
        if (g_offline_chCfgHeader.fHardwareSampleRate == g_ida_ch_rate[i].ch_cfg_value)
        {
            rate = g_ida_ch_rate[i].ch_cfg_value;
            break;
        }
    }
    return rate;
}

// 记录开始处理
static void HandleRecordStart(uint8_t idx)
{
    if (g_offline_record_fil.flag)
    {
        if (g_IdaSystemStatus.st_dev_record.record_status == RECORD_RUN)
        {
            /* 已在记录中（重复的 Record_Start 项）：直接视为运行中 */
            g_schedule_run_status[idx] = STATUS_ING;
            return;
        }
        /* 残留句柄（上次写入错误只 f_close 未清 flag）：清理后重新创建 */
        f_close(&g_offline_record_fil);
        memset(&g_offline_record_fil, 0, sizeof(g_offline_record_fil));
        s_write_cache_pos = 0;
        g_IdaSystemStatus.st_dev_record.record_status = RECORD_IDLE;
    }

    usb_printf("Record_Start\n");

    memset(&g_recorde_file_head, 0, sizeof(g_recorde_file_head));

    record_frame_num = 0;

    g_recorde_file_head.nVersion = 16002;
    g_recorde_file_head.nCreateTime = SoftTimeGetEpochNanosecond();
    g_recorde_file_head.nDeviceChNum = g_offline_chCfgHeader.nTotalChannelNum;
    g_recorde_file_head.nRecordNum = g_enabled_ch_cnt;
    g_recorde_file_head.nFrameNum = 0;
    g_recorde_file_head.nRecordMask = 0;
    g_recorde_file_head.nHeaderLength = sizeof(RECORD_FILE_HEADER) +
                                        sizeof(ChannelTableHeader) +
                                        sizeof(ChannelTableElem) * g_enabled_ch_cnt +
                                        sizeof(DeviceDetailInfo) +
                                        sizeof(DSAGlobalParams) +
                                        sizeof(SignalDataSource) * g_offline_GlobalParam.nSignalCount +
                                        sizeof(TriggerParamHeaderDSP);
    g_recorde_file_head.nIndexPos = 0;
    g_recorde_file_head.nFrameDataSize = BLOCK_LEN;
    g_recorde_file_head.nIsCalculate = 0;

    g_recorde_file_head.nDataType = UInt16;
    g_recorde_file_head.nUseRangeFactor = 1;
    g_recorde_file_head.nUseCalib = 1;
    g_recorde_file_head.nUseSenserity = 1;

    s_write_cache_pos = 0; // 新文件开始前清空缓冲区
    s_record_bytes_since_sync = 0U;

    file_num++;

    if (CreatOfflineRecordFile(file_num) != FR_OK)
    {
        usb_printf("Create file fail\n");
        g_schedule_run_status[idx] = STATUS_END;
        OfflineModeAbort("create record file failed");
        return;
    }

    g_IdaSystemStatus.st_dev_record.record_status = RECORD_RUN;

    g_schedule_run_status[idx] = STATUS_ING;
}

// 记录结束处理
static void HandleRecordEnd(uint8_t idx)
{
    if (g_IdaSystemStatus.st_dev_record.record_status != RECORD_RUN)
    {
        /* 未在记录（重复/迟到的 Record_End）：直接结束该调度项，避免 STATUS_NO 反复重入 */
        g_schedule_run_status[idx] = STATUS_END;
        return;
    }

    usb_printf("Record_End\n");

    g_IdaSystemStatus.st_dev_record.record_status = RECORD_STOP;

    OfflineDatasRecord();

    g_schedule_run_status[idx] = STATUS_END;
}

// 采集开始处理
static void HandleAcqStart(uint8_t idx, uint32_t elapsed_seconds)
{
    if (g_schedule_run_status[idx] != STATUS_NO)
    {
        return;
    }

    // -----------------通道配置-----------------
    g_ch_enable_mask = 0;
    g_enabled_ch_cnt = 0;
    memset(g_spi_adc_cnt, 0, sizeof(g_spi_adc_cnt));

    // --------------测试24通道存储--------------------
    // g_offline_chCfgHeader.nTotalChannelNum = 24;

    // for (size_t i = 0; i < g_offline_chCfgHeader.nTotalChannelNum; i++)
    // {
    //     g_offline_chCfgParam[i].nChannelID = i;
    // }
    // // --------------测试24通道存储--------------------

    for (size_t i = 0; i < g_offline_chCfgHeader.nTotalChannelNum; i++)
    {
        int32_t ch_id = g_offline_chCfgParam[i].nChannelID;
        if (g_offline_chCfgParam[0].nChannelID == 1)
            ch_id -= 1;

        if (ch_id >= 0 && ch_id < ADC_CH_TOTAL)
        {
            g_ch_enable_mask |= (1u << ch_id);
            g_enabled_chs[g_enabled_ch_cnt++] = (uint8_t)ch_id; // 按上位机顺序记录

            uint8_t spi_idx = ch_id % SPI_NUM;
            uint8_t adc_pos = ch_id / SPI_NUM;
            if ((adc_pos + 1) > g_spi_adc_cnt[spi_idx])
                g_spi_adc_cnt[spi_idx] = adc_pos + 1;
        }
    }

    usb_printf("spi_adc_cnt: [%d, %d, %d]  mask=0x%06lX\n",
               g_spi_adc_cnt[0], g_spi_adc_cnt[1], g_spi_adc_cnt[2],
               g_ch_enable_mask);

    // -----------------------统计使能通道数-----------------------------------

    uint32_t enabled_cnt = 0;
    for (uint8_t i = 0; i < ADC_CH_TOTAL; i++)
        if (g_ch_enable_mask & (1u << i))
            enabled_cnt++;
    g_recorde_file_head.nRecordNum = enabled_cnt;

    usb_printf("g_recorde_file_head.nRecordNum: %d \n", g_recorde_file_head.nRecordNum);

    // ------------------------采样率配置----------------------------------

    uint32_t sample_rate = GetOfflineSampleRate();

    usb_printf("sample_rate:%lu\r\n", (unsigned long)sample_rate);

    g_offline_sample_rate = (float)sample_rate;

    // ------------------------启动采集----------------------------------

    if (sample_rate == 0U)
    {
        usb_printf("[Offline ACQ_Start] sample rate %.1f Hz not in table, abort offline\r\n",
                   (double)g_offline_chCfgHeader.fHardwareSampleRate);
        g_schedule_run_status[idx] = STATUS_END;
        OfflineModeAbort("invalid sample rate");
        return;
    }

    {
        uint32_t requested_rate = sample_rate;
        AdcCollectMode mode;

        sample_rate = AdcCollectorMatchSampleRate(sample_rate, enabled_cnt);
        if (sample_rate == 0U)
        {
            usb_printf("[Offline ACQ_Start] rejected: enable_cnt=%u requested=%lu exceeds mode budget\r\n",
                       (unsigned int)enabled_cnt,
                       (unsigned long)requested_rate);
            g_schedule_run_status[idx] = STATUS_END;
            OfflineModeAbort("sample rate/channel budget exceeded");
            return;
        }

        mode = AdcCollectorSelectMode(sample_rate);
        usb_printf("ACQ_Start: enable_cnt=%u requested=%lu actual=%lu mode=%s\n",
                   (unsigned int)enabled_cnt,
                   (unsigned long)requested_rate,
                   (unsigned long)sample_rate,
                   (mode == ADC_COLLECT_MODE_DMA) ? "DMA" : "POLL");

        CfgAdcSampleRate(sample_rate);

        /* ---------- 配置桥路子设备 ---------- */
        {
            int8_t bridge_ret;
            bridge_ret = bridge_config_all_subdevs(g_offline_chCfgParam, g_offline_chCfgHeader.nTotalChannelNum, sample_rate);
            if (bridge_ret != 0)
            {
                usb_printf("[Offline ACQ_Start] Bridge subdev config failed, ret=%d\r\n", bridge_ret);
                /* 桥路配置失败不阻塞采集启动，仅记录日志 */
            }
            else
            {
                usb_printf("[Offline ACQ_Start] Bridge subdev config success\r\n");
            }
        }
        /* ----------------------------------- */

        g_IdaSystemStatus.st_dev_run.run_flag = 1;
        AdcCollectorContrl(g_IdaSystemStatus.st_dev_run.run_flag);
    }
    // ----------------------------------

    usb_printf("ACQ_Start: starting acquisition\n");

    g_schedule_run_status[idx] = STATUS_ING;

    // 有持续时间限制且已超时，则立即结束
    if (g_offline_ScheduleParam[idx].param1 > 0)
    {
        uint32_t duration_end = (uint32_t)g_offline_ScheduleParam[idx].param0 +
                                (uint32_t)g_offline_ScheduleParam[idx].param1;

        if (elapsed_seconds >= duration_end)
        {
            g_IdaSystemStatus.st_dev_run.run_flag = 0;
            AdcCollectorContrl(0);
            g_schedule_run_status[idx] = STATUS_END;
        }
    }
}

/* 把指定类型的运行中调度项标记为结束。
 * 用于 Record_End / ACQ_Stop 显式结束时，避免对应的 Record_Start / ACQ_Start
 * 因 param1=0（无自动时长）永远停留在 STATUS_ING，导致计划无法收尾、离线模式无法退出。 */
static void OfflineEndActiveItems(int action_type)
{
    for (uint8_t i = 0; i < g_offline_GlobalParam.nScheduleCount; i++)
    {
        if ((g_offline_ScheduleParam[i].nType == action_type) &&
            (g_schedule_run_status[i] == STATUS_ING))
        {
            g_schedule_run_status[i] = STATUS_END;
        }
    }
}

static void ExecuteScheduleAction(uint8_t idx, uint32_t elapsed_seconds)
{
    switch (g_offline_ScheduleParam[idx].nType)
    {

    case Record_Start:
        HandleRecordStart(idx);
        break;

    case Record_End:
        HandleRecordEnd(idx);
        OfflineEndActiveItems(Record_Start);
        g_schedule_run_status[idx] = STATUS_END;
        break;

    case ACQ_Start:
        HandleAcqStart(idx, elapsed_seconds);
        break;

    case ACQ_Stop:

        if (g_IdaSystemStatus.st_dev_run.run_flag)
        {
            g_IdaSystemStatus.st_dev_run.run_flag = 0;
            AdcCollectorContrl(0);
        }

        OfflineEndActiveItems(ACQ_Start);
        g_schedule_run_status[idx] = STATUS_END;
        break;

    default:
        /* 未实现/未知动作：标记结束，避免 STATUS_NO 每圈反复执行、计划永远不结束 */
        usb_printf("[Offline] unsupported schedule action type=%d (idx=%u), skipped\r\n",
                   g_offline_ScheduleParam[idx].nType, (unsigned int)idx);
        g_schedule_run_status[idx] = STATUS_END;
        break;
    }
}

/* 配置加载失败类型 */
typedef enum
{
    CFG_ERR_NONE = 0,
    CFG_ERR_NO_FILE = 1, /* 文件不存在 */
    CFG_ERR_CORRUPT = 2, /* 文件内容非法 */
    CFG_ERR_FS = 3,      /* 文件系统错误 */
} OfflineCfgErrType;

#define CFG_RETRY_INTERVAL_MS (5000U) /* 两次重试间最小间隔 */
#define CFG_RETRY_MAX (3U)            /* 最多重试次数，超出后退出离线模式 */

/* 退出离线模式并恢复运行状态。
 * 用于配置缺失/校验失败、调度动作执行失败、记录写入错误等异常路径，
 * 避免 g_offline_mode / start_flag 一直保持 1 导致设备卡在离线态：
 * USB 在线配置被拒、数据不显示、必须断电重启才能恢复。 */
static void OfflineModeAbort(const char *reason)
{
    uint8_t record_status = g_IdaSystemStatus.st_dev_record.record_status;

    if (g_IdaSystemStatus.st_dev_run.run_flag)
    {
        g_IdaSystemStatus.st_dev_run.run_flag = 0;
        AdcCollectorContrl(0);
    }
    AdcCbClear();

    if (record_status == RECORD_RUN)
    {
        g_IdaSystemStatus.st_dev_record.record_status = RECORD_STOP;
        OfflineDatasRecord(); /* 刷缓存、回写文件头、关闭文件并置 RECORD_IDLE */
    }
    else if ((record_status == RECORD_ERROR) || (g_offline_record_fil.flag != 0))
    {
        if (g_offline_record_fil.flag != 0)
        {
            f_close(&g_offline_record_fil);
        }
        memset(&g_offline_record_fil, 0, sizeof(g_offline_record_fil));
        s_write_cache_pos = 0;
        g_IdaSystemStatus.st_dev_record.record_status = RECORD_IDLE;
    }

    g_IdaSystemStatus.st_dev_offline.start_flag = 0;
    g_IdaSystemStatus.st_dev_offline.event_flag = 0;
    g_IdaSystemStatus.st_dev_offline.run_status = 0;
    g_offline_mode = 0;

    usb_printf("[Offline] exit offline mode: %s\r\n", reason);
}

void offline_processor(uint8_t mode)
{
    static uint8_t prev_mode = WORKMODE_ONLINE;
    static uint32_t base_tick_ms = 0;
    static uint8_t config_done = 0;

    /* 配置重试状态（模式切换时清零） */
    static OfflineCfgErrType s_cfg_err_type = CFG_ERR_NONE;
    static uint32_t s_cfg_retry_tick = 0;
    static uint8_t s_cfg_retry_cnt = 0;

    // ---------------------------
    // 1 模式切换处理
    // ---------------------------

    if (mode != prev_mode)
    {
        usb_printf("Workmode change\n");

        usb_printf("[WMC] offline_mode=%d prev=%d | "
                   "run_flag=%d record_status=%d "
                   "collect_cfg_flag=%d config_done=%d "
                   "elapsed_ms=%lu schedule_count=%d\n",
                   mode, prev_mode,
                   g_IdaSystemStatus.st_dev_run.run_flag,
                   g_IdaSystemStatus.st_dev_record.record_status,
                   g_IdaSystemStatus.st_dev_run.collect_cfg_flag,
                   config_done,
                   HAL_GetTick() - base_tick_ms,
                   g_offline_GlobalParam.nScheduleCount);

        /* 同时打印所有调度项状态 */
        for (uint8_t i = 0; i < g_offline_GlobalParam.nScheduleCount; i++)
        {
            usb_printf("[WMC] schedule[%d] type=%d status=%d "
                       "param0=%.1f param1=%d elapsed=%lu\n",
                       i,
                       g_offline_ScheduleParam[i].nType,
                       g_schedule_run_status[i],
                       (double)g_offline_ScheduleParam[i].param0,
                       g_offline_ScheduleParam[i].param1,
                       HAL_GetTick() / 1000);
        }

        if (g_IdaSystemStatus.st_dev_run.run_flag)
        {
            g_IdaSystemStatus.st_dev_run.run_flag = 0;
            AdcCollectorContrl(0);
        }

        AdcCbClear();

        SysRunStatusInit();

        prev_mode = mode;
        config_done = 0;
        s_cfg_err_type = CFG_ERR_NONE;
        s_cfg_retry_tick = 0;
        s_cfg_retry_cnt = 0;
        base_tick_ms = HAL_GetTick();
    }

    if (mode != WORKMODE_OFFLINE)
        return;

    // ---------------------------
    // 2 离线配置（含缺失/损坏处理）
    // ---------------------------

    if (!config_done)
    {
        uint32_t now_ms = HAL_GetTick();

        /* 上次已失败：超过最大重试次数则退出离线模式、恢复在线待机；
         * 否则等待重试间隔后重试（保留 SD/eMMC 上电未就绪的容错）。 */
        if (s_cfg_err_type != CFG_ERR_NONE)
        {
            if (s_cfg_retry_cnt >= CFG_RETRY_MAX)
            {
                usb_printf("[Offline] Config load failed (err=%d, retries=%u),"
                           " exit offline mode\r\n",
                           (int)s_cfg_err_type, s_cfg_retry_cnt);
                OfflineModeAbort("offline config unavailable");
                return;
            }

            /* 未超最大次数：等待重试间隔 */
            if ((now_ms - s_cfg_retry_tick) < CFG_RETRY_INTERVAL_MS)
                return;

            usb_printf("[Offline] Retrying config load (attempt %u/%u)...\n",
                       s_cfg_retry_cnt + 1, CFG_RETRY_MAX);
        }

        s_cfg_retry_tick = HAL_GetTick();

        /* 先用 f_stat 判断文件是否存在，给出更准确的提示 */
        FILINFO fno;
        FRESULT fres = f_stat(OFFLINE_SCHEDULE_FILE, &fno);
        if (fres == FR_NO_FILE || fres == FR_NO_PATH)
        {
            s_cfg_err_type = CFG_ERR_NO_FILE;
            s_cfg_retry_cnt++;
            g_IdaSystemStatus.st_dev_run.collect_cfg_flag = COLLECT_CFG_ERR;
            usb_printf("[Offline] Config file not found: '%s'"
                       " (retry %u/%u, next in %us)\n",
                       OFFLINE_SCHEDULE_FILE,
                       s_cfg_retry_cnt, CFG_RETRY_MAX,
                       CFG_RETRY_INTERVAL_MS / 1000U);
            return;
        }
        else if (fres != FR_OK)
        {
            s_cfg_err_type = CFG_ERR_FS;
            s_cfg_retry_cnt++;
            g_IdaSystemStatus.st_dev_run.collect_cfg_flag = COLLECT_CFG_ERR;
            usb_printf("[Offline] FS error when checking config: res=%d"
                       " (retry %u/%u)\n",
                       fres, s_cfg_retry_cnt, CFG_RETRY_MAX);
            return;
        }

        /* 文件存在，尝试读取并校验 */
        if (GetOfflineCfgParam(OFFLINE_SCHEDULE_FILE) < 0)
        {
            s_cfg_err_type = CFG_ERR_CORRUPT;
            s_cfg_retry_cnt++;
            g_IdaSystemStatus.st_dev_run.collect_cfg_flag = COLLECT_CFG_ERR;
            usb_printf("[Offline] Failed to parse config (retry %u/%u)\n",
                       s_cfg_retry_cnt, CFG_RETRY_MAX);
            return;
        }

        if (CheckOfflineCfgParam() < 0)
        {
            s_cfg_err_type = CFG_ERR_CORRUPT;
            s_cfg_retry_cnt++;
            g_IdaSystemStatus.st_dev_run.collect_cfg_flag = COLLECT_CFG_ERR;
            usb_printf("[Offline] Config validation failed (retry %u/%u)\n",
                       s_cfg_retry_cnt, CFG_RETRY_MAX);
            return;
        }

        /* 配置加载成功 */
        s_cfg_err_type = CFG_ERR_NONE;
        s_cfg_retry_cnt = 0;
        g_IdaSystemStatus.st_dev_run.collect_cfg_flag = COLLECT_CFG_OK;

        /* 从配置中查表确定采样率，找不到则保底 25600 Hz */
        uint32_t sample_rate = GetOfflineSampleRate();

        if (sample_rate == 0)
        {
            usb_printf("[Offline] Sample rate %.1f Hz not in table,"
                       " using default 25600 Hz\n",
                       g_offline_chCfgHeader.fHardwareSampleRate);
            sample_rate = 25600;
        }

        /* 在配置成功时才重置时间基准，避免调度时序偏移 */
        base_tick_ms = HAL_GetTick();
        config_done = 1;

        // 离线计划启动时
        g_IdaSystemStatus.st_dev_offline.start_flag = 1;
    }

    // ---------------------------
    // 3 计算运行时间
    // ---------------------------

    uint32_t now_ms = HAL_GetTick();
    uint32_t elapsed_ms = SafeElapsedMs(base_tick_ms, now_ms);
    uint32_t elapsed_seconds = elapsed_ms / 1000;

    // ---------------------------
    // 4 执行调度
    // ---------------------------

    for (uint8_t i = 0; i < g_offline_GlobalParam.nScheduleCount; i++)
    {
        ScheduleStatus *status = &g_schedule_run_status[i];

        if (*status == STATUS_END)
            continue;

        uint32_t start_time = (uint32_t)g_offline_ScheduleParam[i].param0;

        if (elapsed_seconds < start_time)
            continue;

        // ---------- 未执行 ----------
        if (*status == STATUS_NO)
        {
            ExecuteScheduleAction(i, elapsed_seconds);

            /* 动作失败可能已退出离线模式：立即停止本轮调度，避免继续执行后续项 */
            if (g_offline_mode == 0U)
            {
                return;
            }

            // if (*status == STATUS_NO)
            //     *status = STATUS_ING;

            continue;
        }

        // ---------- 运行中 ----------
        if (*status == STATUS_ING)
        {
            uint32_t duration = (uint32_t)g_offline_ScheduleParam[i].param1;

            if (duration == 0)
                continue;

            if (elapsed_seconds >= start_time + duration)
            {
                *status = STATUS_END;

                if (g_offline_ScheduleParam[i].nType == Record_Start)
                {
                    HandleRecordEnd(i);
                    usb_printf("Offline schedule Record_Start %d ended (Record_End)\n", i);
                }

                if (g_offline_ScheduleParam[i].nType == ACQ_Start)
                {
                    g_IdaSystemStatus.st_dev_run.run_flag = 0;
                    AdcCollectorContrl(0);
                    usb_printf("Offline schedule ACQ_Start %d ended\r\n", i);
                }
            }
        }
    }

    /* 所有调度项执行完毕：统一退出离线模式，避免 start_flag / g_offline_mode 残留 */
    if (g_offline_GlobalParam.nScheduleCount > 0U)
    {
        uint8_t all_end = 1U;
        for (uint8_t i = 0; i < g_offline_GlobalParam.nScheduleCount; i++)
        {
            if (g_schedule_run_status[i] != STATUS_END)
            {
                all_end = 0U;
                break;
            }
        }
        if (all_end)
        {
            OfflineModeAbort("schedule finished");
            return;
        }
    }

    // ---------------------------
    // 5 数据记录
    // ---------------------------

    if (g_IdaSystemStatus.st_dev_run.run_flag &&
        g_IdaSystemStatus.st_dev_record.record_status == RECORD_RUN)
    {
        if (g_offline_record_fil.flag)
        {
            OfflineDatasRecord();
        }
    }

    /* 记录写入错误：退出离线模式，避免停在“看似运行、实际无数据”的离线态 */
    if (g_IdaSystemStatus.st_dev_record.record_status == RECORD_ERROR)
    {
        usb_printf("[Offline] record write error, exit offline mode\r\n");
        OfflineModeAbort("record write error");
    }
}

void SysRunStatusInit(void)
{
    g_IdaSystemStatus.st_dev_run.collect_cfg_flag = COLLECT_CFG_INIT;
    g_IdaSystemStatus.st_dev_run.run_flag = 0;
    g_IdaSystemStatus.st_dev_run.record_flag = 0;
    g_IdaSystemStatus.st_dev_run.err_flag = 0;
    g_IdaSystemStatus.st_dev_record.record_status = RECORD_IDLE;
    g_IdaSystemStatus.st_dev_offline.start_flag = 0;
    g_IdaSystemStatus.st_dev_offline.event_flag = 0;
    memset(&g_offline_chCfgHeader, 0, sizeof(g_offline_chCfgHeader));
    memset(g_offline_chCfgParam, 0, sizeof(g_offline_chCfgParam));
    memset(&g_offline_GlobalParam, 0, sizeof(g_offline_GlobalParam));
    memset(g_offline_ScheduleParam, 0, sizeof(g_offline_ScheduleParam));
    memset(&g_recorde_file_head, 0, sizeof(g_recorde_file_head));
    memset(g_schedule_run_status, 0, sizeof(g_schedule_run_status));
}
/**
 * @brief 带超时的文件读取函数
 * @param fp 文件指针
 * @param buff 缓冲区
 * @param btr 要读取的字节数
 * @param br 实际读取的字节数
 * @param timeout_ms 超时时间（毫秒）
 * @return FRESULT 结果
 */
FRESULT f_read_timeout(FIL *fp, void *buff, UINT btr, UINT *br, uint32_t timeout_ms)
{
    uint32_t start_tick = HAL_GetTick();
    FRESULT res;

    // 创建一个临时的文件操作函数，带超时检测
    do
    {
        res = f_read(fp, buff, btr, br);
        if (res == FR_OK)
        {
            return res;
        }

        // 检查是否超时
        if ((HAL_GetTick() - start_tick) > timeout_ms)
        {
            return FR_TIMEOUT; // 超时错误
        }

        // 短暂延时后重试
        HAL_Delay(1);
    } while (res == FR_DISK_ERR || res == FR_NOT_READY);

    return res;
}

static int8_t GetOfflineCfgParam(const char *f_name)
{
    FIL fil;
    UINT br;
    FRESULT res;
    const uint32_t FILE_OP_TIMEOUT = 5000;

    res = f_open(&fil, f_name, FA_READ);
    if (res != FR_OK)
    {
        usb_printf("Failed to open config file '%s': %d\n", f_name, res);
        return -13;
    }

// 统一错误处理宏，避免重复的 f_close + return
#define READ_CHECK(buf, size, errcode)                                     \
    do                                                                     \
    {                                                                      \
        UINT _expect = (UINT)(size);                                       \
        res = f_read_timeout(&fil, (buf), _expect, &br, FILE_OP_TIMEOUT);  \
        if (res != FR_OK || br != _expect)                                 \
        {                                                                  \
            usb_printf("Read failed at step %d: res=%d br=%u expect=%u\n", \
                       (errcode), res, br, _expect);                       \
            f_close(&fil);                                                 \
            return (errcode);                                              \
        }                                                                  \
    } while (0)

    // ── ChannelTableHeader ────────────────────────────────────────────────
    READ_CHECK(&g_offline_chCfgHeader, sizeof(g_offline_chCfgHeader), -1);

    if (g_offline_chCfgHeader.nTotalChannelNum > 24)
    {
        usb_printf("Invalid nTotalChannelNum: %u\n", g_offline_chCfgHeader.nTotalChannelNum);
        f_close(&fil);
        return -1;
    }

    // ── ChannelTableElem ──────────────────────────────────────────────────
    READ_CHECK(&g_offline_chCfgParam[0],
               g_offline_chCfgHeader.nTotalChannelNum * sizeof(ChannelTableElem), -3);

    // ── DSAGlobalParams ───────────────────────────────────────────────────
    READ_CHECK(&g_offline_GlobalParam, sizeof(g_offline_GlobalParam), -5);

    if (g_offline_GlobalParam.nScheduleCount > OFFLINE_SCHEDULE_ITEM_MAX)
    {
        usb_printf("Invalid nScheduleCount: %u\n", g_offline_GlobalParam.nScheduleCount);
        f_close(&fil);
        return -5;
    }

    usb_printf("nTotalChannelNum:%u nBlockSize:%u nScheduleCount:%u nSignalCount:%u\n",
               g_offline_chCfgHeader.nTotalChannelNum,
               g_offline_GlobalParam.nBlockSize,
               g_offline_GlobalParam.nScheduleCount,
               g_offline_GlobalParam.nSignalCount);

    // ── SignalDataSource ──────────────────────────────────────────────────
    READ_CHECK(&g_offline_signal_source[0],
               g_offline_GlobalParam.nSignalCount * sizeof(SignalDataSource), -7);

    // ── TriggerParamHeaderDSP ─────────────────────────────────────────────
    READ_CHECK(&g_offline_TriggerParamHeader, sizeof(TriggerParamHeaderDSP), -9);

    // ── ScheduleParams ────────────────────────────────────────────────────
    READ_CHECK(&g_offline_ScheduleParam[0],
               g_offline_GlobalParam.nScheduleCount * sizeof(ScheduleParams), -11);

#undef READ_CHECK

    res = f_close(&fil);
    if (res != FR_OK)
    {
        usb_printf("Failed to close file: %d\n", res);
        return -12;
    }

    usb_printf("Successfully loaded offline config from '%s'\n", f_name);
    return 0;
}

/**
 * @brief 校验离线配置参数的有效性
 * @return int8_t  0 表示校验通过，负值表示失败：
 *                  -1      : 总通道数无效 (须满足 0 < n <= MAX_OFFLINE_CHANNELS)
 *                  -2～-25 : 第 (|ret|-2) 个通道的 ID 与索引不匹配
 *                  -26     : 计划表数量无效 (须满足 0 < n <= MAX_OFFLINE_SCHEDULES)
 */
static int8_t CheckOfflineCfgParam(void)
{

#define MAX_OFFLINE_CHANNELS 24U
#define MAX_OFFLINE_SCHEDULES OFFLINE_SCHEDULE_ITEM_MAX

    // 1. 校验总通道数
    if (g_offline_chCfgHeader.nTotalChannelNum == 0 ||
        g_offline_chCfgHeader.nTotalChannelNum > MAX_OFFLINE_CHANNELS)
    {
        usb_printf("Check failed: invalid nTotalChannelNum (%u), must be 1..%u\n",
                   g_offline_chCfgHeader.nTotalChannelNum, MAX_OFFLINE_CHANNELS);
        return -1;
    }

    // 2. 校验每个通道 ID 是否从 0 开始连续递增
    for (uint8_t i = 0; i < g_offline_chCfgHeader.nTotalChannelNum; i++)
    {
        uint8_t expected = i;
        if (g_offline_chCfgParam[i].nChannelID != expected)
        {
            usb_printf("Check failed: channel[%u].nChannelID = %u, expected %u\n",
                       i, g_offline_chCfgParam[i].nChannelID, expected); // 原来 expected 写成了 i
            return -(int8_t)(i + 2);
        }
    }

    // 3. 校验计划表数量
    if (g_offline_GlobalParam.nScheduleCount == 0 ||
        g_offline_GlobalParam.nScheduleCount > MAX_OFFLINE_SCHEDULES)
    {
        usb_printf("Check failed: invalid nScheduleCount (%u), must be 1..%u\n",
                   g_offline_GlobalParam.nScheduleCount, MAX_OFFLINE_SCHEDULES);
        return -26;
    }

    // 打印计划表内容（调试用，正式版本可用条件编译包裹）
    // #ifdef DEBUG_OFFLINE_CFG
    for (uint8_t i = 0; i < g_offline_GlobalParam.nScheduleCount; i++)
    {
        usb_printf("ScheduleParam[%u]: type=%d param0=%f param1=%d\n",
                   i,
                   g_offline_ScheduleParam[i].nType,
                   (double)g_offline_ScheduleParam[i].param0,
                   g_offline_ScheduleParam[i].param1);
    }
    // #endif

    usb_printf("Offline config validation passed\n");

#undef MAX_OFFLINE_CHANNELS
#undef MAX_OFFLINE_SCHEDULES

    // // --------------24通道测试------------------
    // g_offline_chCfgHeader.nTotalChannelNum = 24;
    // g_offline_GlobalParam.nSignalCount = 24;

    // for (size_t i = 0; i < g_offline_chCfgHeader.nTotalChannelNum; i++)
    // {
    //     if (i >= 3)
    //     {
    //         memcpy(&g_offline_chCfgParam[i], &g_offline_chCfgParam[0], sizeof(ChannelTableElem));
    //         memcpy(&g_offline_signal_source[i], &g_offline_signal_source[0], sizeof(SignalDataSource));
    //     }

    //     g_offline_chCfgParam[i].nChannelID = i;
    //     g_offline_signal_source[i].nSignalID = i;
    // }
    // // --------------24通道测试------------------

    return 0;
}

/**
 * @brief 创建离线记录文件并写入所有头部信息
 * @param file_num 文件序号（用于生成文件名，如 00000001.rec）
 * @return FRESULT 操作结果，FR_OK 表示成功，其它值表示失败
 */
FRESULT CreatOfflineRecordFile(uint32_t file_num)
{
    char file_name[64];
    FRESULT res;
    UINT bw;

    // 1. 构建文件名
    snprintf(file_name, sizeof(file_name), "%s/%08u.rec", RECORD_FILE_PATH, file_num);

    // 2. 确保目录存在
    res = f_mkdir(RECORD_FILE_PATH);
    if (res != FR_OK && res != FR_EXIST)
    {
        usb_printf("Failed to create directory '%s': %d\n", RECORD_FILE_PATH, res);
        return res;
    }

    // 3. 打开文件（强制覆盖）
    res = f_open(&g_offline_record_fil, file_name, FA_CREATE_ALWAYS | FA_WRITE);
    if (res != FR_OK)
    {
        if (res == FR_EXIST) // 理论上 CREATE_ALWAYS 不应出现此情况，但以防万一
        {
            f_unlink(file_name);
            res = f_open(&g_offline_record_fil, file_name, FA_CREATE_ALWAYS | FA_WRITE);
        }
        if (res != FR_OK)
        {
            usb_printf("Failed to open file '%s' for writing: %d\n", file_name, res);
            return res;
        }
    }

// 4. 定义写入段落的统一处理宏（大幅减少重复代码）
#define WRITE_STRUCT(ptr, size, desc)                                                       \
    do                                                                                      \
    {                                                                                       \
        res = f_write_dma_safe(&g_offline_record_fil, (const uint8_t *)(ptr), (size), &bw); \
        if (res != FR_OK || bw != (size))                                                   \
        {                                                                                   \
            usb_printf("Failed to write %s to file '%s': res=%d, wrote=%u/%u\n",            \
                       (desc), file_name, res, bw, (UINT)(size));                           \
            f_close(&g_offline_record_fil);                                                 \
            return res ? res : FR_DENIED;                                                   \
        }                                                                                   \
    } while (0)

    // 5. 按顺序写入各个部分
    WRITE_STRUCT(&g_recorde_file_head, sizeof(g_recorde_file_head), "file header");

    WRITE_STRUCT(&g_offline_chCfgHeader, sizeof(g_offline_chCfgHeader), "channel config header");

    for (size_t i = 0; i < g_offline_chCfgHeader.nTotalChannelNum; i++)
    {
        const uint8_t sens_idx = g_SubDevicelnfo[i / 3].Sensitivity;
        const float sensitivity = (sens_idx < 8) ? g_sensitivity_map[sens_idx] : 12.5f;

        g_offline_chCfgParam[i].fSampleRateIndex = g_offline_sample_rate;

        g_offline_chCfgParam[i].fSensitivity = sensitivity;
        g_offline_chCfgParam[i].fChRangeTransOffset = -2.5;
        g_offline_chCfgParam[i].fChRangeTransFactor = 5 / 65536.0;
    }

    WRITE_STRUCT(&g_offline_chCfgParam[0], g_offline_chCfgHeader.nTotalChannelNum * sizeof(g_offline_chCfgParam[0]), "channel config parameters");

    DeviceDetailInfo device_info = {0};
    WRITE_STRUCT(&device_info, sizeof(device_info), "device info");

    WRITE_STRUCT(&g_offline_GlobalParam, sizeof(g_offline_GlobalParam), "global parameters");

    WRITE_STRUCT(g_offline_signal_source, sizeof(SignalDataSource) * g_offline_GlobalParam.nSignalCount, "global parameters");

    WRITE_STRUCT(&g_offline_TriggerParamHeader, sizeof(TriggerParamHeaderDSP), "trigger header");

    // 6. 全部写入成功
    usb_printf("Offline record file created successfully: %s\n", file_name);

#undef WRITE_STRUCT

    return FR_OK;
}

static void OfflineDatasRecord(void)
{
    FRESULT res;
    UINT bw;

    g_offline_GlobalParam.nBlockSize = BLOCK_LEN;
    const uint32_t block_bytes = (uint32_t)g_offline_GlobalParam.nBlockSize * sizeof(short);

    /* ── 1. 检查是否有足够数据（所有使能通道都需满足 nBlockSize 个采样点）── */
    for (uint8_t i = 0; i < ADC_CH_TOTAL; i++)
    {
        if (!(g_ch_enable_mask & (1u << i)))
            continue;
        if (!g_cb_ch[i] || cb_size(g_cb_ch[i]) < (int)block_bytes)
        {
            /* 数据不足：若此时已请求停止，跳过本帧直接收尾 */
            if (g_IdaSystemStatus.st_dev_record.record_status == RECORD_STOP)
                goto do_finalize;
            return; /* 否则正常等待下次 */
        }
    }

    /* ── 2. 按通道逐个写入 [RECORD_FRAMEHEADER + 数据] ── */
    static short ch_buf[BLOCK_LEN];

    for (uint8_t ch = 0; ch < ADC_CH_TOTAL; ch++)
    {
        if (!(g_ch_enable_mask & (1u << ch)))
            continue;

        RECORD_FRAMEHEADER rec_hdr;

        // memset(&rec_hdr, 0, sizeof(rec_hdr));
        memcpy(&rec_hdr, &g_offline_signal_source[ch].localColumnX, sizeof(AoLocalColumn));

        rec_hdr.RecLocalColumn.nNanoSec = SoftTimeGetEpochNanosecond() / NANOSECONDS_PER_SECOND;
        rec_hdr.RecLocalColumn.gp0 = rec_hdr.RecLocalColumn.nNanoSec;
        rec_hdr.RecLocalColumn.gp10 = BLOCK_LEN;
        rec_hdr.RecLocalColumn.gp11 = ch;

        rec_hdr.nValidNum = (unsigned int)g_offline_GlobalParam.nBlockSize;
        rec_hdr.nChID = (int)ch;

        record_frame_num++;

        if (record_frame_num == 1)
        {
            g_recorde_file_head.dRecValidStartTime = rec_hdr.RecLocalColumn.nNanoSec;
        }

        res = cache_write(&g_offline_record_fil, &rec_hdr, sizeof(rec_hdr));
        if (res != FR_OK)
        {
            usb_printf("[Record] ch%u: write header failed, res=%d\n", ch, res);
            g_IdaSystemStatus.st_dev_record.record_status = RECORD_ERROR;
            cache_flush(&g_offline_record_fil); // ★ 先刷，尽量保留已有数据
            s_write_cache_pos = 0;
            f_close(&g_offline_record_fil);
            memset(&g_offline_record_fil, 0, sizeof(g_offline_record_fil)); /* f_close 不清 flag，必须清零 */
            return;
        }

        cb_read(g_cb_ch[ch], (char *)ch_buf, block_bytes);
        res = cache_write(&g_offline_record_fil, ch_buf, block_bytes);
        if (res != FR_OK)
        {
            usb_printf("[Record] ch%u: write data failed, res=%d\n", ch, res);
            g_IdaSystemStatus.st_dev_record.record_status = RECORD_ERROR;
            cache_flush(&g_offline_record_fil); // ★ 先刷，尽量保留已有数据
            s_write_cache_pos = 0;
            f_close(&g_offline_record_fil);
            memset(&g_offline_record_fil, 0, sizeof(g_offline_record_fil)); /* f_close 不清 flag，必须清零 */
            return;
        }
    }

    static uint32_t last_tell = 0;
    static uint32_t last_time = 0;
    if (HAL_GetTick() - last_time >= RECORD_SPEED_LOG_INTERVAL_MS)
    {
        uint32_t now_tell = f_tell(&g_offline_record_fil) + s_write_cache_pos;
        uint32_t dt_ms = HAL_GetTick() - last_time;
        uint32_t bytes = now_tell - last_tell;
        uint32_t bytes_per_sec = (dt_ms > 0U) ? (uint32_t)(((uint64_t)bytes * 1000ULL) / dt_ms) : 0U;
        usb_printf("Write speed: %lu KB/s (cache=%uKB)\n", bytes_per_sec / 1024U, (unsigned int)(WRITE_CACHE_SIZE / 1024U));
        last_tell = now_tell;
        last_time = HAL_GetTick();
    }

    /* ── 按累计写入字节定期落盘，降低频繁 f_sync 带来的抖动 ── */
    if (s_record_bytes_since_sync >= RECORD_SYNC_BYTES)
    {
        f_sync(&g_offline_record_fil);
        s_record_bytes_since_sync = 0U;
    }

    /* ── 3. 记录停止时的最终处理 ── */
    if (g_IdaSystemStatus.st_dev_record.record_status == RECORD_STOP)
    {
    do_finalize:
        g_recorde_file_head.nFrameNum = record_frame_num;
        g_recorde_file_head.dRecValidEndTime = SoftTimeGetEpochNanosecond() / NANOSECONDS_PER_SECOND;

        // ★ 先把缓冲区刷完
        cache_flush(&g_offline_record_fil);
        s_write_cache_pos = 0; // 确保清零

        res = f_lseek(&g_offline_record_fil, 0);
        if (res == FR_OK)
        {
            res = f_write(&g_offline_record_fil,
                          &g_recorde_file_head,
                          sizeof(g_recorde_file_head),
                          &bw);
        }
        if (res != FR_OK || bw != sizeof(g_recorde_file_head))
            usb_printf("[Record] Failed to update file header, res=%d\n", res);

        f_sync(&g_offline_record_fil);
        f_close(&g_offline_record_fil);

        record_frame_num = 0;
        memset(&g_offline_record_fil, 0, sizeof(g_offline_record_fil));
        g_IdaSystemStatus.st_dev_record.record_status = RECORD_IDLE;

        usb_printf("[Record] Record stopped, total frames=%lu\n",
                   (unsigned long)g_recorde_file_head.nFrameNum);
    }
}

/**
 * @brief 删除后缀不匹配的文件（简单高效版）
 * @param dir_path 目录路径，如："0:/" 或 "0:/data"
 * @param keep_exts 要保留的后缀数组，如：{".jpg", ".txt", NULL}
 * @param timeout_ms 超时时间（毫秒）
 * @return 删除的文件数量，负数表示错误
 */
static int delete_files_by_extension(const char *dir_path,
                                     const char *keep_exts[],
                                     uint32_t timeout_ms)
{
    FRESULT res;
    DIR dir;
    FILINFO fno;
    int deleted = 0;
    uint32_t start_tick;

    /* 参数检查 */
    if (dir_path == NULL || keep_exts == NULL)
    {
        return -1;
    }

    start_tick = HAL_GetTick();

    /* 打开目录 */
    res = f_opendir(&dir, dir_path);
    if (res != FR_OK)
    {
        usb_printf("delete_files_by_extension f_opendir : %d \n", res);
        return -2;
    }

    /* 遍历目录 */
    while (1)
    {
        char full_path[256];

        /* 读取目录项 */
        res = f_readdir(&dir, &fno);
        if (res != FR_OK || fno.fname[0] == 0)
        {
            break; /* 错误或结束 */
        }

        /* 跳过目录和特殊文件 */
        if (fno.fattrib & AM_DIR)
        {
            continue; /* 跳过目录 */
        }

        if (strcmp(fno.fname, ".") == 0 || strcmp(fno.fname, "..") == 0)
        {
            continue; /* 跳过特殊项 */
        }

        /* 检查文件后缀 */
        const char *dot = strrchr(fno.fname, '.');

        /* 情况1: 文件没有后缀 */
        if (dot == NULL)
        {
            /* 如果配置不允许无后缀文件，则删除 */
            int found = 0;
            for (int i = 0; keep_exts[i] != NULL; i++)
            {
                if (strcmp("", keep_exts[i]) == 0)
                {
                    found = 1;
                    break;
                }
            }
            if (!found)
            {
                goto delete_file;
            }
            continue;
        }

        /* 情况2: 检查后缀是否在保留列表中 */
        int should_keep = 0;
        for (int i = 0; keep_exts[i] != NULL; i++)
        {
            /* 不区分大小写比较 */
            if (strcasecmp(dot, keep_exts[i]) == 0)
            {
                should_keep = 1;
                break;
            }
        }

        /* 如果不在保留列表中，删除文件 */
        if (!should_keep)
        {

        delete_file:
            snprintf(full_path, sizeof(full_path), "%s/%s", dir_path, fno.fname);

            res = f_unlink(full_path);
            if (res == FR_OK)
            {
                deleted++;

                usb_printf("delete_files_by_extension  %s\n", fno.fname);
            }
            else
            {
                usb_printf("delete_files_by_extension  %s (error: %d)\n", fno.fname, res);
            }
        }
    }

    /* 关闭目录 */
    f_closedir(&dir);

    return deleted;
}
