#include "app_common.h"
#include "usbd_cdc_if.h"

#include "usbd_core.h"
#include "usbd_desc.h"
#include "usbd_cdc.h"

#include "./SYSTEM/delay/delay.h"
#include "./LIBS/lib_usb_protocol/slidingWindowReceiver_c.h"
#include "./LIBS/lib_usb_protocol/usb_protocol.h"
#include "./LIBS/lib_circular_buffer/CircularBuffer.h"
#include "./LIBS/lib_dwt/lib_dwt_timestamp.h"
#include "./LIBS/lib_base_calculation/calculate_check.h"
#include "./LIBS/lib_file_utils/file_utils.h"
#include "./LIBS/lib_ini_fatfs/ini_fatfs.h"
#include "./MALLOC/malloc.h"
#include "usb_processor.h"
#include "collector_processor.h"
#include "rs485_processor.h"
#include "./FATFS/exfuns/fattester.h"
#include "offline_processor.h"
#include "./BSP/MMC/mmc_sdcard.h"
#include "./FATFS/source/ff.h"
#include "./BSP/RS485/rs485.h"
#include "dataType.h"
#include "bridge_config.h"
#include <stdbool.h>

/*
 * The network profile contains local credentials and is intentionally not
 * tracked. A credential-free fallback keeps the firmware buildable when the
 * deployment-specific header is absent; in that case no provisioning request
 * is generated.
 */
#if defined(__has_include)
#if __has_include("link_config.local.h")
#include "link_config.local.h"
#define LINK_CONFIG_LOCAL_PROFILE_PRESENT 1
#endif
#endif
#ifndef LINK_CONFIG_LOCAL_PROFILE_PRESENT
#define LINK_CONFIG_LOCAL_PROFILE_PRESENT 0
#define LINK_CONFIG_WIFI_SSID ""
#define LINK_CONFIG_WIFI_PASSWORD ""
#define LINK_CONFIG_SERVER_HOST "192.168.1.100"
#define LINK_CONFIG_SERVER_PORT 12365
#endif

/*********************************************************************************/

/*********************************************************************************/
FRESULT clear_file_content(const char *path);
static uint32_t USB_DetectPeriod(void);

static uint32_t USB_Connect_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_DetectRequest_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_Disconnect_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_DevConfig_Done(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_CollectChCfg_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_Run_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_Stop_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_Display_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_Upgrad_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_OfflineCfg_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);

static uint32_t USB_SubDevConfig_Update(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);

static uint32_t USB_SubDevConfig_Read(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);

static uint32_t USB_SubDevId_Update(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);

static uint32_t USB_GetFilelist(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_DeleteFile(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
/* ida_config.c：RX 帧队列排空——下载重发爆发期间让路用，保证 STOP/ACK 及时 */
extern void app_service_rx_frames(void);

static uint32_t USB_DownloadFileStart(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_DownloadFileStop(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_DownloadFileDataAck(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_CalibrationRead(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_CalibrationWrite(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);
static uint32_t USB_Zeroing_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);

static uint32_t PackReplyWithoutDatas(uint32_t event_id);
static uint32_t PackReplyWithoutDatasParam(uint32_t event_id, int32_t param0);
static void USB_LinkConfig_Init(void);
static void USB_LinkConfig_Process(void);
static uint32_t USB_LinkConfig_Ack(uint8_t *data_in,
                                 uint32_t data_len,
                                 FrameHeadInfo *frame_head,
                                 UserDataHeadInfo *user_head);
static uint32_t USB_BridgeStatus_Update(uint8_t *data_in,
                                        uint32_t data_len,
                                        FrameHeadInfo *frame_head,
                                        UserDataHeadInfo *user_head);
static uint32_t USB_LinkCfg_Set(uint8_t *data_in,
                                uint32_t data_len,
                                FrameHeadInfo *frame_head,
                                UserDataHeadInfo *user_head);
static uint32_t USB_LinkCfg_Read(uint8_t *data_in,
                                 uint32_t data_len,
                                 FrameHeadInfo *frame_head,
                                 UserDataHeadInfo *user_head);
static uint32_t USB_LinkCfg_Query(uint8_t *data_in,
                                  uint32_t data_len,
                                  FrameHeadInfo *frame_head,
                                  UserDataHeadInfo *user_head);
static void USB_LinkConfig_RequestProvision(void);

/* 协议处理函数指针类型：
 * @param data_in: 解包后的用户数据
 * @param data_len: 用户数据长度
 * @param frame_head: 帧头信息指针
 * @param user_head: 用户数据头指针
 * @return: 回复包长度
 */
typedef uint32_t (*usb_protocol_handler)(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head);

typedef struct
{
    uint32_t usb_frame_tag;                  // frame id
    usb_protocol_handler usb_process_handle; // protocol handler
} USB_ProtocoItems;

/*接收数据解包*/
static const USB_ProtocoItems protocol_getdata[] =
    {
        {DVS_INIT_CONNECT, USB_Connect_Reply},
        {DVS_INIT_DETECT, USB_DetectRequest_Reply},
        {DVS_INIT_DISCONNECT, USB_Disconnect_Reply},
        {DVS_INIT_DEVCONFIG_UPDATE_Done, USB_DevConfig_Done},
        {DVS_INIT_SUB_DEVCONFIG_UPDATE_Done, USB_SubDevConfig_Update},
        {DVS_INIT_SUB_DEVCONFIG_READ_Done, USB_SubDevConfig_Read},
        {DVS_INIT_SUB_ID_UPDATE_Done, USB_SubDevId_Update},
        {DVSARM_CSP_START, USB_CollectChCfg_Reply},
        {DVSARM_RUN, USB_Run_Reply},
        {DVSARM_STOP, USB_Stop_Reply},
        {DVSARM_DISPNEXT, USB_Display_Reply},
        {DVS_INIT_ARM_UPGRADE_REQ, USB_Upgrad_Reply},
        {DVS_CSP_OFFLINE_SETCONFIG, USB_OfflineCfg_Reply},

        {DVS_FILE_GET_FILELIST, USB_GetFilelist},
        {DVS_FILE_DELETE, USB_DeleteFile},
        {DVS_FILE_DOWNLOAD_START, USB_DownloadFileStart},
        {DVS_FILE_DOWNLOAD_STOP, USB_DownloadFileStop},
        {DVS_FILE_DOWNLOAD_DATA_ACK, USB_DownloadFileDataAck},
        {DVS_FILE_CALIBRATION_READ, USB_CalibrationRead},
        {DVS_FILE_CALIBRATION_WRITE, USB_CalibrationWrite},

        {DVS_INIT_ZEROING, USB_Zeroing_Reply},
        {DVS_INIT_WIFI_CONNECT_OK, USB_LinkConfig_Ack},
        {DVS_INIT_BRIDGE_STATUS, USB_BridgeStatus_Update},
        {DVS_INIT_LINK_CFG_SET, USB_LinkCfg_Set},
        {DVS_INIT_LINK_CFG_READ, USB_LinkCfg_Read},
        {DVS_INIT_LINK_CFG_QUERY, USB_LinkCfg_Query},
};

/*********************************************************************************/

USBD_HandleTypeDef g_usbd_handle = {0};

uint64_t g_reset_time = 0;

#define LINK_CONFIG_RETRY_INTERVAL_MS       (2000U)
#define LINK_CONFIG_ERROR_RETRY_INTERVAL_MS (5000U)
#define BRIDGE_STATUS_TIMEOUT_MS            (6000U)
#define LINK_CONFIG_PAYLOAD_FIXED_SIZE      (12U)
#define LINK_CONFIG_PAYLOAD_CRC_SIZE        (4U)
#define LINK_CONFIG_PAYLOAD_MAX_SIZE        \
    (LINK_CONFIG_PAYLOAD_FIXED_SIZE +       \
     LINK_CONFIG_SSID_MAX_LENGTH +          \
     LINK_CONFIG_PASSWORD_MAX_LENGTH +      \
     LINK_CONFIG_SERVER_HOST_MAX_LENGTH +   \
     LINK_CONFIG_PAYLOAD_CRC_SIZE)

typedef struct
{
    bool initialized;
    bool enabled;
    bool pending;
    uint32_t transaction_id;
    uint32_t next_attempt_tick;
    uint32_t attempt_count;
    int32_t last_ack_status;
    bool last_ack_valid;
    uint32_t last_settle_tick; /* 最近一次 ACK 成功/启动时刻（周期重发用） */
} USB_LinkConfigState;

static USB_LinkConfigState g_link_config_state = {0};

typedef struct
{
    bool valid; /* eMMC profile loaded (or accepted from PC command) */
    char wifi_ssid[LINK_PC_CFG_SSID_LEN];
    char wifi_password[LINK_PC_CFG_PASSWORD_LEN];
    char server_host[LINK_PC_CFG_HOST_LEN];
    uint16_t server_port;
} USB_LinkProfile;

/* The profile lives on the SRAMEX heap: the fixed RW_IRAM1 region is nearly
 * full and this structure is only needed when provisioning is actually used.
 * NULL means "not allocated" (fall back to the compile-time profile). */
static USB_LinkProfile *s_link_profile = NULL;

static USB_LinkProfile *usb_link_profile_get(void)
{
    if (s_link_profile == NULL)
    {
        s_link_profile = (USB_LinkProfile *)mymalloc(SRAMEX, sizeof(USB_LinkProfile));
        if (s_link_profile != NULL)
        {
            memset(s_link_profile, 0, sizeof(*s_link_profile));
        }
    }
    return s_link_profile;
}

typedef struct
{
    bool valid;
    uint32_t last_rx_tick;
    BridgeStatusPayload payload;
} USB_BridgeStatusState;

static USB_BridgeStatusState g_bridge_status_state = {0};

/* ── Runtime link profile persisted on eMMC ("0:/LinkCfg.bin") ─────────────
 * The PC writes the WiFi bridge profile through DVS_INIT_LINK_CFG_SET; the
 * file is loaded at boot (before the first provisioning attempt) and wins
 * over the compile-time link_config.local.h defaults. */

#define LINK_CFG_BIN_PATH "0:/LinkCfg.bin"
#define LINK_CFG_BIN_MAGIC (0x46434B4CUL) /* "LKCF" */
#define LINK_CFG_BIN_VERSION (1U)

static void copy_text_field(char *dst, uint32_t dst_size, const char *src, uint32_t src_size);

typedef struct
{
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    uint32_t payload_len;
    uint32_t payload_crc32;
} LinkCfgBinHeader;

static void usb_link_profile_from_macros(USB_LinkProfile *profile)
{
    memset(profile, 0, sizeof(*profile));
    copy_text_field(profile->wifi_ssid, LINK_PC_CFG_SSID_LEN,
                    LINK_CONFIG_WIFI_SSID, (uint32_t)strlen(LINK_CONFIG_WIFI_SSID));
    copy_text_field(profile->wifi_password, LINK_PC_CFG_PASSWORD_LEN,
                    LINK_CONFIG_WIFI_PASSWORD, (uint32_t)strlen(LINK_CONFIG_WIFI_PASSWORD));
    copy_text_field(profile->server_host, LINK_PC_CFG_HOST_LEN,
                    LINK_CONFIG_SERVER_HOST, (uint32_t)strlen(LINK_CONFIG_SERVER_HOST));
    profile->server_port = (uint16_t)LINK_CONFIG_SERVER_PORT;
    profile->valid = true;
}

static int8_t link_config_save_to_bin(const USB_LinkProfile *profile)
{
    FIL fil;
    FRESULT res;
    UINT bw = 0U;
    LinkCfgBinHeader hdr;

    if (profile == NULL)
    {
        return RET_ERROR;
    }

    hdr.magic = LINK_CFG_BIN_MAGIC;
    hdr.version = LINK_CFG_BIN_VERSION;
    hdr.reserved = 0U;
    hdr.payload_len = (uint32_t)sizeof(*profile);
    hdr.payload_crc32 = (uint32_t)make_crc32((unsigned char *)profile,
                                             (unsigned int)sizeof(*profile));

    res = f_open(&fil, LINK_CFG_BIN_PATH, FA_CREATE_ALWAYS | FA_WRITE);
    if (res != FR_OK)
    {
        return RET_ERROR;
    }

    res = f_write(&fil, &hdr, sizeof(hdr), &bw);
    if ((res == FR_OK) && (bw != (UINT)sizeof(hdr)))
    {
        res = FR_DISK_ERR;
    }
    if (res == FR_OK)
    {
        res = f_write(&fil, profile, sizeof(*profile), &bw);
    }
    if ((res == FR_OK) && (bw != (UINT)sizeof(*profile)))
    {
        res = FR_DISK_ERR;
    }
    if (res == FR_OK)
    {
        (void)f_sync(&fil);
    }
    (void)f_close(&fil);
    return (res == FR_OK) ? RET_OK : RET_ERROR;
}

static int8_t link_config_load_from_bin(USB_LinkProfile *profile)
{
    FIL fil;
    FRESULT res;
    UINT br = 0U;
    LinkCfgBinHeader hdr;

    if (profile == NULL)
    {
        return RET_ERROR;
    }

    res = f_open(&fil, LINK_CFG_BIN_PATH, FA_READ);
    if (res != FR_OK)
    {
        return RET_ERROR;
    }

    res = f_read(&fil, &hdr, sizeof(hdr), &br);
    if ((res != FR_OK) || (br != (UINT)sizeof(hdr)))
    {
        (void)f_close(&fil);
        return RET_ERROR;
    }
    if ((hdr.magic != LINK_CFG_BIN_MAGIC) ||
        (hdr.version != LINK_CFG_BIN_VERSION) ||
        (hdr.payload_len != (uint32_t)sizeof(*profile)))
    {
        (void)f_close(&fil);
        return RET_ERROR;
    }

    res = f_read(&fil, profile, sizeof(*profile), &br);
    (void)f_close(&fil);
    if ((res != FR_OK) || (br != (UINT)sizeof(*profile)))
    {
        return RET_ERROR;
    }
    if ((uint32_t)make_crc32((unsigned char *)profile, (unsigned int)sizeof(*profile)) !=
        hdr.payload_crc32)
    {
        return RET_ERROR;
    }
    return RET_OK;
}

struct UserData *g_user_data;

/*********************************************************************************/

#define DEVICE_INFO_BIN_PATH "0:/DeviceInfo.bin"
#define DEVICE_INFO_BIN_MAGIC (0x31495644UL) /* "DVI1" */
#define DEVICE_INFO_BIN_VERSION (1U)

typedef struct
{
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    uint32_t payload_len;
    uint32_t payload_crc32;
} DeviceInfoBinHeader;

static void copy_text_field(char *dst, uint32_t dst_size, const char *src, uint32_t src_size)
{
    uint32_t i;

    if ((dst == NULL) || (src == NULL) || (dst_size == 0U))
    {
        return;
    }

    for (i = 0U; i < (dst_size - 1U); i++)
    {
        if ((i >= src_size) || (src[i] == '\0'))
        {
            break;
        }
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

static void device_info_set_defaults(void)
{
    memset(&g_dev_info, 0, sizeof(g_dev_info));
    strcpy((char *)g_dev_info.Version, FIRMWARE_VERSION);
    strcpy((char *)g_dev_info.DeviceName, DEFAULT_DEVICENAME);
    strcpy((char *)g_dev_info.AccessCode, DEFAULT_ACCESSCODE);
    strcpy((char *)g_dev_info.SerialNumber, DEFAULT_SERIALNUMBER);
    g_dev_info.DeviceType = DEFAULT_DEVICETYPE;
}

static void device_info_print_detail(const char *tag)
{
    const char *name = (tag == NULL) ? "g_dev_info" : tag;

    usb_printf("[%s] Version      : %s\r\n", name, g_dev_info.Version);
    usb_printf("[%s] DeviceName   : %s\r\n", name, g_dev_info.DeviceName);
    usb_printf("[%s] AccessCode   : %s\r\n", name, g_dev_info.AccessCode);
    usb_printf("[%s] SerialNumber : %s\r\n", name, g_dev_info.SerialNumber);
    usb_printf("[%s] DeviceType   : %ld\r\n", name, (long)g_dev_info.DeviceType);
    usb_printf("[%s] IsConnected  : %ld\r\n", name, (long)g_dev_info.IsConnected);
    usb_printf("[%s] SubDeviceNum : %u\r\n", name, (unsigned int)g_dev_info.SubDeviceNum);
    usb_printf("[%s] TotalDiskKB  : %.1f\r\n", name, g_dev_info.fTotalDiskSapce);
    usb_printf("[%s] FreeDiskKB   : %.1f\r\n", name, g_dev_info.fFreeDiskSpace);
}

static int8_t device_info_save_to_bin(const DeviceInfo *info)
{
    FIL fil;
    FRESULT res;
    UINT bw = 0U;
    DeviceInfoBinHeader hdr;
    uint32_t crc32;

    if (info == NULL)
    {
        return RET_ERROR;
    }

    crc32 = (uint32_t)make_crc32((unsigned char *)info, (unsigned int)sizeof(DeviceInfo));
    hdr.magic = DEVICE_INFO_BIN_MAGIC;
    hdr.version = DEVICE_INFO_BIN_VERSION;
    hdr.reserved = 0U;
    hdr.payload_len = sizeof(DeviceInfo);
    hdr.payload_crc32 = crc32;

    res = f_open(&fil, DEVICE_INFO_BIN_PATH, FA_CREATE_ALWAYS | FA_WRITE);
    if (res != FR_OK)
    {
        return RET_ERROR;
    }

    res = f_write(&fil, &hdr, sizeof(hdr), &bw);
    if ((res == FR_OK) && (bw != (UINT)sizeof(hdr)))
    {
        res = FR_DISK_ERR;
    }
    if (res == FR_OK)
    {
        res = f_write(&fil, info, sizeof(DeviceInfo), &bw);
    }
    if ((res == FR_OK) && (bw != (UINT)sizeof(DeviceInfo)))
    {
        res = FR_DISK_ERR;
    }
    if (res == FR_OK)
    {
        (void)f_sync(&fil);
    }
    (void)f_close(&fil);
    return (res == FR_OK) ? RET_OK : RET_ERROR;
}

static int8_t device_info_load_from_bin(DeviceInfo *info)
{
    FIL fil;
    FRESULT res;
    UINT br = 0U;
    DeviceInfoBinHeader hdr;
    uint32_t crc32;

    if (info == NULL)
    {
        return RET_ERROR;
    }

    res = f_open(&fil, DEVICE_INFO_BIN_PATH, FA_READ);
    if (res != FR_OK)
    {
        return RET_ERROR;
    }

    if (f_size(&fil) == sizeof(DeviceInfo))
    {
        /* Legacy format: payload only */
        res = f_read(&fil, info, sizeof(DeviceInfo), &br);
        (void)f_close(&fil);
        if ((res != FR_OK) || (br != (UINT)sizeof(DeviceInfo)))
        {
            return RET_ERROR;
        }
    }
    else
    {
        res = f_read(&fil, &hdr, sizeof(hdr), &br);
        if ((res != FR_OK) || (br != (UINT)sizeof(hdr)))
        {
            (void)f_close(&fil);
            return RET_ERROR;
        }
        if ((hdr.magic != DEVICE_INFO_BIN_MAGIC) ||
            (hdr.version != DEVICE_INFO_BIN_VERSION) ||
            (hdr.payload_len != sizeof(DeviceInfo)))
        {
            (void)f_close(&fil);
            return RET_ERROR;
        }

        res = f_read(&fil, info, sizeof(DeviceInfo), &br);
        (void)f_close(&fil);
        if ((res != FR_OK) || (br != (UINT)sizeof(DeviceInfo)))
        {
            return RET_ERROR;
        }

        crc32 = (uint32_t)make_crc32((unsigned char *)info, (unsigned int)sizeof(DeviceInfo));
        if (crc32 != hdr.payload_crc32)
        {
            return RET_ERROR;
        }
    }

    info->Version[STR_32 - 1] = '\0';
    info->DeviceName[STR_32 - 1] = '\0';
    info->AccessCode[STR_32 - 1] = '\0';
    info->SerialNumber[STR_32 - 1] = '\0';
    strcpy((char *)info->Version, FIRMWARE_VERSION);
    return RET_OK;
}

void usb_device_info_reload_from_file(void)
{
    if (device_info_load_from_bin(&g_dev_info) != RET_OK)
    {
        device_info_set_defaults();
        (void)device_info_save_to_bin(&g_dev_info);
        device_info_print_detail("DeviceInfo-Default");
    }
    else
    {
        device_info_print_detail("DeviceInfo-Load");
    }
}

static void device_info_update_from_detail(const DeviceDetailInfo *dev_detail)
{
    if (dev_detail == NULL)
    {
        return;
    }

    copy_text_field((char *)g_dev_info.Version, STR_32, dev_detail->SoftwareVersion, STR_32);
    strcpy((char *)g_dev_info.Version, FIRMWARE_VERSION);
    copy_text_field((char *)g_dev_info.DeviceName, STR_32, dev_detail->DeviceName, STR_32);
    copy_text_field((char *)g_dev_info.AccessCode, STR_32, dev_detail->AccessCode, STR_32);
    copy_text_field((char *)g_dev_info.SerialNumber, STR_32, dev_detail->SerialNumber, STR_32);
    g_dev_info.DeviceType = dev_detail->DeviceType;
}

void usb_init(void)
{
    device_info_set_defaults();

#if UPGRADE_ON
    // ────────────────────────────────────────────────
    // STM32H7 推荐方式：使用 HAL 彻底去初始化并复位 USB
    // ────────────────────────────────────────────────

    __disable_irq(); // 先关闭中断，避免干扰

    // 1. 如果已存在 USB 句柄，先调用 DeInit（清理 HAL 内部状态）
    if (g_usbd_handle.pClassData != NULL || g_usbd_handle.dev_state != USBD_STATE_DEFAULT)
    {
        USBD_DeInit(&g_usbd_handle);
    }

// 2. 关闭 USB 时钟（根据您的配置选择 HS 或 FS）
#if defined(USE_USB_HS_IN_FS) || defined(DEVICE_HS)
    __HAL_RCC_USB_OTG_HS_CLK_DISABLE();
    // __HAL_RCC_USB_OTG_HS_ULPI_CLK_DISABLE(); // 如果用了 ULPI PHY
#else
    __HAL_RCC_USB_OTG_FS_CLK_DISABLE();
#endif

// 3. 强制复位 USB 外设（H7 使用 RCC_AHBxRSTR）
#if defined(USE_USB_HS_IN_FS) || defined(DEVICE_HS)
    __HAL_RCC_USB_OTG_HS_FORCE_RESET();
    HAL_Delay(20);
    __HAL_RCC_USB_OTG_HS_RELEASE_RESET();
#else
    __HAL_RCC_USB_OTG_FS_FORCE_RESET();
    HAL_Delay(20);
    __HAL_RCC_USB_OTG_FS_RELEASE_RESET();
#endif

// 4. 清除 USB 中断挂起（防止残留中断触发）
#if defined(USE_USB_HS_IN_FS) || defined(DEVICE_HS)
    NVIC_DisableIRQ(OTG_HS_IRQn);
    NVIC_ClearPendingIRQ(OTG_HS_IRQn);
#else
    NVIC_DisableIRQ(OTG_FS_IRQn);
    NVIC_ClearPendingIRQ(OTG_FS_IRQn);
#endif

    HAL_Delay(50); // 等待硬件稳定

    __enable_irq();

// ────────────────────────────────────────────────
#endif

    /* 鍒濆鍖朥SB */
    USBD_Init(&g_usbd_handle, &CDC_Desc, DEVICE_HS);
    USBD_RegisterClass(&g_usbd_handle, USBD_CDC_CLASS);
    USBD_CDC_RegisterInterface(&g_usbd_handle, &USBD_CDC_fops);
    USBD_Start(&g_usbd_handle);

    // ----------------------

    g_user_data = (struct UserData *)mymalloc(SRAMEX, sizeof(struct UserData));
}

void SystemStatusInit(void)
{
    memset((void *)&g_IdaSystemStatus, 0, sizeof(g_IdaSystemStatus));
}

static uint32_t PackReplyWithoutDatas(uint32_t event_id)
{
    FrameHeadInfo frame_head = create_default_frame_head(0);
    UserDataHeadInfo user_head = create_user_data_head(event_id,
                                                       SOURCE_TYPE_NO_DATA,
                                                       DESTINATION_ARM_TO_PC,
                                                       0);

    uint32_t packet_len = 0;
    pack_data(NULL, 0, &user_head, &frame_head, &packet_len);
    return packet_len;
}

static uint32_t PackReplyWithoutDatasParam(uint32_t event_id, int32_t param0)
{
    FrameHeadInfo frame_head = create_default_frame_head(0);
    UserDataHeadInfo user_head = create_user_data_head(event_id,
                                                       SOURCE_TYPE_NO_DATA,
                                                       DESTINATION_ARM_TO_PC,
                                                       0);

    uint32_t packet_len = 0;
    user_head.nParameters0 = param0;
    pack_data(NULL, 0, &user_head, &frame_head, &packet_len);
    return packet_len;
}

static void link_config_write_u16_le(uint8_t *destination, uint16_t value)
{
    destination[0] = (uint8_t)(value & 0xFFU);
    destination[1] = (uint8_t)((value >> 8) & 0xFFU);
}

static void link_config_write_u32_le(uint8_t *destination, uint32_t value)
{
    destination[0] = (uint8_t)(value & 0xFFU);
    destination[1] = (uint8_t)((value >> 8) & 0xFFU);
    destination[2] = (uint8_t)((value >> 16) & 0xFFU);
    destination[3] = (uint8_t)((value >> 24) & 0xFFU);
}

static bool link_config_text_is_valid(const char *text,
                                      size_t max_length,
                                      bool allow_empty,
                                      size_t *length)
{
    size_t text_length = 0;

    if (text == NULL)
    {
        return false;
    }

    while (text[text_length] != '\0')
    {
        const unsigned char character = (unsigned char)text[text_length];
        if ((character == 0U) || (character < 0x20U) || (character == 0x7FU))
        {
            return false;
        }
        ++text_length;
        if (text_length > max_length)
        {
            return false;
        }
    }

    if (!allow_empty && (text_length == 0U))
    {
        return false;
    }

    if (length != NULL)
    {
        *length = text_length;
    }
    return true;
}

static uint32_t link_config_next_transaction_id(void)
{
    static uint32_t next_transaction_id;
    static bool initialized;

    if (!initialized)
    {
        /*
         * Seed from the STM32 unique ID and the current boot tick so a
         * STM32 reboot cannot reuse a transaction ID that the ESP32 already
         * associated with an older configuration.
         */
        next_transaction_id = HAL_GetUIDw0() ^
                             HAL_GetUIDw1() ^
                             HAL_GetUIDw2() ^
                             (HAL_GetTick() << 16);
        next_transaction_id &= 0x7FFFFFFFU;
        if (next_transaction_id == 0U)
        {
            next_transaction_id = 1U;
        }
        initialized = true;
    }

    const uint32_t transaction_id = next_transaction_id++;
    if (next_transaction_id == 0U)
    {
        next_transaction_id = 1U;
    }
    return transaction_id;
}

static bool USB_LinkConfig_SendRequest(uint32_t transaction_id)
{
    USB_LinkProfile profile;
    const char *ssid;
    const char *password;
    const char *server_host;
    uint32_t configured_server_port;
    uint16_t server_port;

    const USB_LinkProfile *stored = usb_link_profile_get();
    if ((stored != NULL) && stored->valid)
    {
        profile = *stored;
    }
    else
    {
        usb_link_profile_from_macros(&profile);
    }
    ssid = profile.wifi_ssid;
    password = profile.wifi_password;
    server_host = profile.server_host;
    configured_server_port = profile.server_port;
    size_t ssid_length = 0U;
    size_t password_length = 0U;
    size_t server_host_length = 0U;
    uint8_t payload[LINK_CONFIG_PAYLOAD_MAX_SIZE];
    size_t payload_length = 0U;
    uint32_t crc32;

    if (!link_config_text_is_valid(ssid,
                                   LINK_CONFIG_SSID_MAX_LENGTH,
                                   false,
                                   &ssid_length) ||
        !link_config_text_is_valid(password,
                                   LINK_CONFIG_PASSWORD_MAX_LENGTH,
                                   true,
                                   &password_length) ||
        !link_config_text_is_valid(server_host,
                                   LINK_CONFIG_SERVER_HOST_MAX_LENGTH,
                                   false,
                                   &server_host_length) ||
        (configured_server_port == 0U) ||
        (configured_server_port > 65535U))
    {
        usb_printf("[LinkConfig] Invalid local network profile metadata\r\n");
        return false;
    }
    server_port = (uint16_t)configured_server_port;

    memset(payload, 0, sizeof(payload));
    payload[0] = (uint8_t)LINK_CONFIG_PAYLOAD_VERSION;
    payload[1] = (uint8_t)(LINK_CONFIG_FLAG_SSID |
                            LINK_CONFIG_FLAG_PASSWORD |
                            LINK_CONFIG_FLAG_SERVER_HOST |
                            LINK_CONFIG_FLAG_SERVER_PORT);
    link_config_write_u16_le(&payload[2], (uint16_t)ssid_length);
    link_config_write_u16_le(&payload[4], (uint16_t)password_length);
    link_config_write_u16_le(&payload[6], (uint16_t)server_host_length);
    link_config_write_u16_le(&payload[8], server_port);
    link_config_write_u16_le(&payload[10], 0U);

    payload_length = LINK_CONFIG_PAYLOAD_FIXED_SIZE;
    memcpy(&payload[payload_length], ssid, ssid_length);
    payload_length += ssid_length;
    memcpy(&payload[payload_length], password, password_length);
    payload_length += password_length;
    memcpy(&payload[payload_length], server_host, server_host_length);
    payload_length += server_host_length;

    if (payload_length > (sizeof(payload) - LINK_CONFIG_PAYLOAD_CRC_SIZE))
    {
        usb_printf("[LinkConfig] Local network profile is too large\r\n");
        return false;
    }

    crc32 = make_crc32((unsigned char *)payload, (unsigned int)payload_length);
    link_config_write_u32_le(&payload[payload_length], crc32);
    payload_length += LINK_CONFIG_PAYLOAD_CRC_SIZE;

    FrameHeadInfo frame_head = create_default_frame_head((uint16_t)transaction_id);
    UserDataHeadInfo user_head = create_user_data_head(DVS_INIT_WIFI_CONNECT,
                                                       SOURCE_TYPE_WITH_DATAS,
                                                       DESTINATION_ARM_TO_ESP,
                                                       (uint32_t)payload_length);
    user_head.DataFlag = transaction_id;

    uint32_t packet_length = 0U;
    (void)pack_data(payload,
                    (uint32_t)payload_length,
                    &user_head,
                    &frame_head,
                    &packet_length);

    /* Log metadata only: credential values must never reach the CDC log. */
    usb_printf("[LinkConfig] Request tx=%lu flags=0x%02X ssid_len=%lu password_len=%lu host_len=%lu port=%lu bytes=%lu\r\n",
               (unsigned long)transaction_id,
               (unsigned int)payload[1],
               (unsigned long)ssid_length,
               (unsigned long)password_length,
               (unsigned long)server_host_length,
               (unsigned long)server_port,
               (unsigned long)packet_length);
    return true;
}

static uint32_t USB_LinkConfig_Ack(uint8_t *data_in,
                                 uint32_t data_len,
                                 FrameHeadInfo *frame_head,
                                 UserDataHeadInfo *user_head)
{
    (void)data_in;
    (void)frame_head;

    if ((user_head == NULL) ||
        (user_head->nIsValidFlag != USER_DATA_VALID_CHECK_FLAG) ||
        (user_head->nDestinationID != DESTINATION_ESP_TO_ARM) ||
        (user_head->nSourceType != SOURCE_TYPE_NO_DATA) ||
        (data_len != 0U) || (user_head->nDataLength != 0))
    {
        return 0U;
    }

    if (!g_link_config_state.initialized ||
        !g_link_config_state.pending ||
        (user_head->DataFlag != g_link_config_state.transaction_id))
    {
        return 0U;
    }

    const uint32_t transaction_id = g_link_config_state.transaction_id;
    const int32_t status = user_head->nParameters0;
    const int32_t error_category = user_head->nParameters1;
    g_link_config_state.pending = false;
    g_link_config_state.attempt_count = 0U;
    g_link_config_state.last_ack_status = status;
    g_link_config_state.last_ack_valid = true;

    if (status == 0)
    {
        g_link_config_state.last_settle_tick = HAL_GetTick();
        usb_printf("[LinkConfig] ACK tx=%lu status=0 category=%ld\r\n",
                   (unsigned long)transaction_id,
                   (long)error_category);
        return 0U;
    }

    /*
     * Decode/persistence failures are permanent for this exact payload;
     * retrying them would loop forever. Transport/internal failures are
     * transient and are retried with a new transaction id because the ESP32
     * intentionally replays an ACK for a duplicate transaction id without
     * reapplying it.
     */
    const bool permanent =
        (error_category == LINK_CONFIG_ERROR_MALFORMED) ||
        (error_category == LINK_CONFIG_ERROR_CRC) ||
        (error_category == LINK_CONFIG_ERROR_INVALID_VALUE) ||
        (error_category == LINK_CONFIG_ERROR_UNKNOWN_FLAGS);

    if (permanent)
    {
        usb_printf("[LinkConfig] ACK tx=%lu status=%ld category=%ld; not retrying permanent error\r\n",
                   (unsigned long)transaction_id,
                   (long)status,
                   (long)error_category);
        g_link_config_state.pending = false;
        g_link_config_state.transaction_id = 0U;
        return 0U;
    }

    usb_printf("[LinkConfig] ACK tx=%lu status=%ld category=%ld; scheduling retry\r\n",
               (unsigned long)transaction_id,
               (long)status,
               (long)error_category);
    g_link_config_state.pending = true;
    g_link_config_state.transaction_id = 0U;
    g_link_config_state.next_attempt_tick =
        HAL_GetTick() + LINK_CONFIG_ERROR_RETRY_INTERVAL_MS;
    return 0U;
}

static uint32_t USB_BridgeStatus_Update(uint8_t *data_in,
                                        uint32_t data_len,
                                        FrameHeadInfo *frame_head,
                                        UserDataHeadInfo *user_head)
{
    (void)frame_head;

    if ((data_in == NULL) || (user_head == NULL) ||
        (user_head->nIsValidFlag != USER_DATA_VALID_CHECK_FLAG) ||
        (user_head->nDestinationID != DESTINATION_ESP_TO_ARM) ||
        (user_head->nSourceType != SOURCE_TYPE_WITH_DATAS) ||
        (data_len != (uint32_t)sizeof(BridgeStatusPayload)) ||
        (user_head->nDataLength != (int32_t)sizeof(BridgeStatusPayload)))
    {
        return 0U;
    }

    BridgeStatusPayload status;
    memcpy(&status, data_in, sizeof(status));
    if ((status.wifi_connected < 0) || (status.wifi_connected > 1) ||
        (status.tcp_connected < 0) || (status.tcp_connected > 1) ||
        (status.tcp_connected > status.wifi_connected) ||
        (status.bridge_version <= 0) ||
        (status.reserved[0] != 0U) || (status.reserved[1] != 0U) ||
        (status.reserved[2] != 0U) || (status.reserved[3] != 0U))
    {
        return 0U;
    }

    g_bridge_status_state.payload = status;
    g_bridge_status_state.last_rx_tick = HAL_GetTick();
    g_bridge_status_state.valid = true;

    usb_printf("[BridgeStatus] wifi=%ld tcp=%ld ip=%u.%u.%u.%u version=%ld\r\n",
               (long)status.wifi_connected,
               (long)status.tcp_connected,
               (unsigned int)status.ip[0],
               (unsigned int)status.ip[1],
               (unsigned int)status.ip[2],
               (unsigned int)status.ip[3],
               (long)status.bridge_version);
    return 0U;
}

bool esp32_bridge_present(void)
{
    if (!g_bridge_status_state.valid)
    {
        return false;
    }

    const uint32_t elapsed = HAL_GetTick() - g_bridge_status_state.last_rx_tick;
    return elapsed <= BRIDGE_STATUS_TIMEOUT_MS;
}

/* ── ESP32 配置查询（0x10A9）────────────────────────────────────────────
 * ESP32 侧配置不持久化：其重启/未配置/连接失败时发送本查询，
 * STM32 应答 = 重发 0x1045 配置帧（走既有 0x1045 状态机，带事务号/重试）。 */

static uint32_t USB_LinkCfg_Set(uint8_t *data_in,
                                uint32_t data_len,
                                FrameHeadInfo *frame_head,
                                UserDataHeadInfo *user_head)
{
    LinkPcCfgInfo cfg;
    USB_LinkProfile next;
    size_t ssid_len = 0U;
    size_t pass_len = 0U;
    size_t host_len = 0U;
    int32_t result = RET_OK;

    (void)frame_head;

    if ((data_in == NULL) || (user_head == NULL) ||
        (user_head->nIsValidFlag != USER_DATA_VALID_CHECK_FLAG) ||
        (user_head->nDestinationID != DESTINATION_PC_TO_ARM) ||
        (data_len != (uint32_t)sizeof(LinkPcCfgInfo)) ||
        (user_head->nDataLength != (int32_t)sizeof(LinkPcCfgInfo)))
    {
        return PackReplyWithoutDatasParam(DVS_INIT_LINK_CFG_SET_OK, -1);
    }

    memcpy(&cfg, data_in, sizeof(cfg));
    cfg.wifi_ssid[LINK_PC_CFG_SSID_LEN - 1U] = '\0';
    cfg.wifi_password[LINK_PC_CFG_PASSWORD_LEN - 1U] = '\0';
    cfg.server_host[LINK_PC_CFG_HOST_LEN - 1U] = '\0';

    /* Start from the currently effective profile so segments flagged 0 are
     * preserved across the update. */
    const USB_LinkProfile *current = usb_link_profile_get();
    if ((current != NULL) && current->valid)
    {
        next = *current;
    }
    else
    {
        usb_link_profile_from_macros(&next);
    }

    if (cfg.wifi_valid == 1U)
    {
        if (!link_config_text_is_valid(cfg.wifi_ssid,
                                       LINK_CONFIG_SSID_MAX_LENGTH,
                                       false,
                                       &ssid_len) ||
            !link_config_text_is_valid(cfg.wifi_password,
                                       LINK_CONFIG_PASSWORD_MAX_LENGTH,
                                       true,
                                       &pass_len))
        {
            result = -1;
        }
        else
        {
            copy_text_field(next.wifi_ssid, LINK_PC_CFG_SSID_LEN,
                            cfg.wifi_ssid, (uint32_t)ssid_len);
            copy_text_field(next.wifi_password, LINK_PC_CFG_PASSWORD_LEN,
                            cfg.wifi_password, (uint32_t)pass_len);
            next.valid = true;
        }
    }

    if ((result == RET_OK) && (cfg.server_valid == 1U))
    {
        if (!link_config_text_is_valid(cfg.server_host,
                                       LINK_CONFIG_SERVER_HOST_MAX_LENGTH,
                                       false,
                                       &host_len) ||
            (cfg.server_port == 0U))
        {
            result = -1;
        }
        else
        {
            copy_text_field(next.server_host, LINK_PC_CFG_HOST_LEN,
                            cfg.server_host, (uint32_t)host_len);
            next.server_port = cfg.server_port;
            next.valid = true;
        }
    }

    if (result == RET_OK)
    {
        USB_LinkProfile *stored = usb_link_profile_get();
        if ((stored == NULL) || (link_config_save_to_bin(&next) != RET_OK))
        {
            result = -2; /* persistence failed (heap or eMMC) */
        }
        else
        {
            *stored = next;
            USB_LinkConfig_RequestProvision();
            usb_printf("[LinkCfg] PC set: wifi=%u ssid='%s'(%lu) pass_len=%lu server=%u host='%s'(%lu) port=%u; saved\r\n",
                       (unsigned int)cfg.wifi_valid,
                       next.wifi_ssid, (unsigned long)ssid_len,
                       (unsigned long)pass_len,
                       (unsigned int)cfg.server_valid,
                       next.server_host, (unsigned long)host_len,
                       (unsigned int)cfg.server_port);
        }
    }

    return PackReplyWithoutDatasParam(DVS_INIT_LINK_CFG_SET_OK, result);
}

static uint32_t USB_LinkCfg_Read(uint8_t *data_in,
                                 uint32_t data_len,
                                 FrameHeadInfo *frame_head,
                                 UserDataHeadInfo *user_head)
{
    LinkPcCfgReadInfo reply;
    USB_LinkProfile profile;
    FrameHeadInfo reply_frame_head;
    UserDataHeadInfo reply_user_head;
    uint32_t packet_len = 0U;

    (void)data_in;
    (void)data_len;
    (void)frame_head;
    (void)user_head;

    memset(&reply, 0, sizeof(reply));

    const USB_LinkProfile *stored = usb_link_profile_get();
    if ((stored != NULL) && stored->valid)
    {
        profile = *stored;
    }
    else
    {
        usb_link_profile_from_macros(&profile);
    }
    reply.cfg.wifi_valid = 1U;
    copy_text_field(reply.cfg.wifi_ssid, LINK_PC_CFG_SSID_LEN,
                    profile.wifi_ssid, LINK_PC_CFG_SSID_LEN - 1U);
    copy_text_field(reply.cfg.wifi_password, LINK_PC_CFG_PASSWORD_LEN,
                    profile.wifi_password, LINK_PC_CFG_PASSWORD_LEN - 1U);
    reply.cfg.server_valid = 1U;
    copy_text_field(reply.cfg.server_host, LINK_PC_CFG_HOST_LEN,
                    profile.server_host, LINK_PC_CFG_HOST_LEN - 1U);
    reply.cfg.server_port = profile.server_port;

    reply.bridge_present = esp32_bridge_present() ? 1U : 0U;
    if (g_bridge_status_state.valid)
    {
        reply.wifi_connected = (g_bridge_status_state.payload.wifi_connected > 0) ? 1U : 0U;
        reply.tcp_connected = (g_bridge_status_state.payload.tcp_connected > 0) ? 1U : 0U;
        memcpy(reply.bridge_ip, g_bridge_status_state.payload.ip, sizeof(reply.bridge_ip));
    }
    else
    {
        reply.wifi_connected = 0U;
        reply.tcp_connected = 0U;
    }
    reply.last_ack_status = g_link_config_state.last_ack_valid
                                ? g_link_config_state.last_ack_status
                                : LINK_PC_CFG_ACK_NONE;

    reply_frame_head = create_default_frame_head(0);
    reply_user_head = create_user_data_head(DVS_INIT_LINK_CFG_READ_OK,
                                            SOURCE_TYPE_WITH_DATAS,
                                            DESTINATION_ARM_TO_PC,
                                            (int32_t)sizeof(reply));
    pack_data((const uint8_t *)&reply,
              (uint32_t)sizeof(reply),
              &reply_user_head,
              &reply_frame_head,
              &packet_len);
    return packet_len;
}

/* ESP32 请求配置（0x10A9）：应答 = 重发 0x1045 配置帧（无独立应答帧） */
static uint32_t USB_LinkCfg_Query(uint8_t *data_in,
                                  uint32_t data_len,
                                  FrameHeadInfo *frame_head,
                                  UserDataHeadInfo *user_head)
{
    (void)data_in;
    (void)data_len;
    (void)frame_head;
    (void)user_head;

    usb_printf("[LinkCfg] ESP32 query; kicking provision\r\n");
    USB_LinkConfig_RequestProvision();
    return 0U;
}

static void USB_LinkConfig_Init(void)
{
    if (g_link_config_state.initialized)
    {
        return;
    }

    memset(&g_link_config_state, 0, sizeof(g_link_config_state));
    g_link_config_state.initialized = true;

    /* eMMC persisted profile wins over the compile-time default profile. */
    USB_LinkProfile *profile = usb_link_profile_get();
    USB_LinkProfile loaded;
    if ((profile != NULL) && (link_config_load_from_bin(&loaded) == RET_OK))
    {
        *profile = loaded;
        usb_printf("[LinkConfig] Runtime profile loaded from %s\r\n", LINK_CFG_BIN_PATH);
    }

    bool have_profile = false;
    if ((profile != NULL) && profile->valid)
    {
        size_t ssid_length = 0U;
        size_t password_length = 0U;
        size_t server_host_length = 0U;
        have_profile =
            link_config_text_is_valid(profile->wifi_ssid,
                                      LINK_CONFIG_SSID_MAX_LENGTH,
                                      false,
                                      &ssid_length) &&
            link_config_text_is_valid(profile->wifi_password,
                                      LINK_CONFIG_PASSWORD_MAX_LENGTH,
                                      true,
                                      &password_length) &&
            link_config_text_is_valid(profile->server_host,
                                      LINK_CONFIG_SERVER_HOST_MAX_LENGTH,
                                      false,
                                      &server_host_length) &&
            (profile->server_port != 0U);
        if (!have_profile)
        {
            usb_printf("[LinkConfig] Runtime profile is invalid; falling back\r\n");
            profile->valid = false;
        }
    }

    if (!have_profile && LINK_CONFIG_LOCAL_PROFILE_PRESENT)
    {
        size_t ssid_length = 0U;
        size_t password_length = 0U;
        size_t server_host_length = 0U;
        have_profile =
            link_config_text_is_valid(LINK_CONFIG_WIFI_SSID,
                                      LINK_CONFIG_SSID_MAX_LENGTH,
                                      false,
                                      &ssid_length) &&
            link_config_text_is_valid(LINK_CONFIG_WIFI_PASSWORD,
                                      LINK_CONFIG_PASSWORD_MAX_LENGTH,
                                      true,
                                      &password_length) &&
            link_config_text_is_valid(LINK_CONFIG_SERVER_HOST,
                                      LINK_CONFIG_SERVER_HOST_MAX_LENGTH,
                                      false,
                                      &server_host_length) &&
            ((uint32_t)LINK_CONFIG_SERVER_PORT != 0U) &&
            ((uint32_t)LINK_CONFIG_SERVER_PORT <= 65535U);
        if (!have_profile)
        {
            usb_printf("[LinkConfig] Local network profile metadata is invalid\r\n");
        }
    }

    if (!have_profile)
    {
        usb_printf("[LinkConfig] No usable network profile; provisioning disabled\r\n");
        return;
    }

    g_link_config_state.enabled = true;
    g_link_config_state.pending = true;
    g_link_config_state.transaction_id = 0U;
    g_link_config_state.next_attempt_tick = HAL_GetTick();
    g_link_config_state.attempt_count = 0U;
}

/* Re-arm provisioning with the current profile (boot, or PC link-cfg set). */
static void USB_LinkConfig_RequestProvision(void)
{
    USB_LinkConfig_Init();

    if (!g_link_config_state.enabled)
    {
        g_link_config_state.enabled = true;
    }
    g_link_config_state.pending = true;
    g_link_config_state.transaction_id = 0U;
    g_link_config_state.next_attempt_tick = HAL_GetTick();
    g_link_config_state.attempt_count = 0U;
}

static void USB_LinkConfig_Process(void)
{
    USB_LinkConfig_Init();

    if (!g_link_config_state.enabled)
    {
        return;
    }

    if (!g_link_config_state.pending)
    {
        return;
    }

    /*
     * Never send the credential-bearing frame to an arbitrary CDC host.
     * The ESP32 bridge identifies itself with a recent 0x104B heartbeat.
     */
    if (!esp32_bridge_present())
    {
        return;
    }

    /* pack_data() silently drops a transfer while USB is not configured.
     * Keep the transaction pending and try again once CDC is ready. */
    if (g_usbd_handle.dev_state != USBD_STATE_CONFIGURED)
    {
        return;
    }

    const uint32_t now = HAL_GetTick();
    if ((int32_t)(now - g_link_config_state.next_attempt_tick) < 0)
    {
        return;
    }

    if (g_link_config_state.transaction_id == 0U)
    {
        g_link_config_state.transaction_id = link_config_next_transaction_id();
    }

    if (!USB_LinkConfig_SendRequest(g_link_config_state.transaction_id))
    {
        g_link_config_state.pending = false;
        return;
    }

    ++g_link_config_state.attempt_count;
    g_link_config_state.next_attempt_tick = now + LINK_CONFIG_RETRY_INTERVAL_MS;
    if ((g_link_config_state.attempt_count % 10U) == 0U)
    {
        usb_printf("[LinkConfig] Waiting for ACK tx=%lu attempts=%lu\r\n",
                   (unsigned long)g_link_config_state.transaction_id,
                   (unsigned long)g_link_config_state.attempt_count);
    }
}

static void fill_default_subdev_info(SubDevicelnfo *info)
{
    if (info == NULL)
    {
        return;
    }

    memset(info, 0, sizeof(SubDevicelnfo));
    strcpy((char *)&info->SerialNumber[0], "MIRA3102501001");
    strcpy((char *)&info->DeviceName[0], Name_Mini_SliceAccel);
    strcpy((char *)&info->Version[0], "1.0.0.0_20260114");
    info->DeviceType = Mini_SliceAccel;
    info->SlotId = 1;
    info->Sensitivity = 3;
}

static uint8_t build_device_report_payload(uint8_t *send_frame, uint32_t *send_len)
{
    uint8_t i;
    uint8_t subdev_count = 0U;
    uint8_t *subdev_ptr;
    SubDevicelnfo default_subdev;

    if ((send_frame == NULL) || (send_len == NULL))
    {
        return 0U;
    }

    subdev_ptr = send_frame + sizeof(DeviceInfo);
    for (i = 0U; i < SUBDEV_NUM_MAX; i++)
    {
        if (g_subdev_valid[i] != 0U)
        {
            memcpy(subdev_ptr, &g_SubDevicelnfo[i], sizeof(SubDevicelnfo));
            subdev_ptr += sizeof(SubDevicelnfo);
            subdev_count++;
        }
    }

    if (subdev_count == 0U)
    {
        fill_default_subdev_info(&default_subdev);
        memcpy(subdev_ptr, &default_subdev, sizeof(SubDevicelnfo));
        subdev_ptr += sizeof(SubDevicelnfo);
        subdev_count = 1U;
    }

    g_dev_info.IsConnected = (g_IdaSystemStatus.st_dev_link.link_status == USB_CONNECTED) ? 1 : 0;
    g_dev_info.SubDeviceNum = subdev_count;

    memcpy(send_frame, &g_dev_info, sizeof(DeviceInfo));
    *send_len = sizeof(DeviceInfo) + sizeof(SubDevicelnfo) * subdev_count;
    return subdev_count;
}

static uint32_t USB_DetectPeriod(void)
{
    uint8_t serial_num = 0;
    uint8_t send_frame[sizeof(DeviceInfo) + sizeof(SubDevicelnfo) * SUBDEV_NUM_MAX];
    uint32_t send_len = 0;

    // 发送数据
    build_device_report_payload(send_frame, &send_len);
    FrameHeadInfo frame_head = create_default_frame_head(serial_num);
    UserDataHeadInfo user_head = create_user_data_head(DVS_INIT_DETECT,
                                                       SOURCE_TYPE_WITH_DATAS,
                                                       DESTINATION_ARM_TO_PC,
                                                       send_len);
    uint32_t packet_len = 0;
    pack_data(send_frame, send_len, &user_head, &frame_head, &packet_len);
    return packet_len;
}

/* 处理PC->ARM的DVS_INIT_DETECT(0x1001)：PC「读取设备信息」是同步等待应答的
 * （发 0x1001 后等 0x1002/0x1001/0x1004，超时 5s）。此前派发表没有本事件，
 * 请求被静默丢弃，PC 只能碰运气等 MCU 的周期广播（未连接 5s / 已连接 20s 一次），
 * 表现为"回读设备信息非常慢还超时"。现在收到即回 0x1002 + 设备报告载荷
 * （与周期广播同载荷），等待方立即被唤醒。 */
static uint32_t USB_DetectRequest_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)data_in;
    (void)data_len;
    (void)frame_head;
    (void)user_head;

    uint8_t send_frame[sizeof(DeviceInfo) + sizeof(SubDevicelnfo) * SUBDEV_NUM_MAX];
    uint32_t send_len = 0;
    build_device_report_payload(send_frame, &send_len);

    FrameHeadInfo reply_frame_head = create_default_frame_head(0);
    UserDataHeadInfo reply_user_head = create_user_data_head(DVS_INIT_DETECT_OK,
                                                             SOURCE_TYPE_WITH_DATAS,
                                                             DESTINATION_ARM_TO_PC,
                                                             send_len);
    uint32_t packet_len = 0;
    pack_data(send_frame, send_len, &reply_user_head, &reply_frame_head, &packet_len);
    return packet_len;
}

// 处理PC->ARM的DVS_INIT_CONNECT事件
static uint32_t USB_Connect_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *fHead, UserDataHeadInfo *userHead)
{
    (void)data_in;  // 未使用用户数据
    (void)data_len; // 未使用用户数据长度
    (void)fHead;    // 未使用帧头

    g_IdaSystemStatus.st_dev_link.link_status = USB_CONNECTED;
    if (userHead != NULL)
    {
        if (SoftTimeSyncFromNanoSecond(userHead->nNanoSecond) == RET_OK)
        {
            usb_printf("[Time] Synced from USB_Connect_Reply, ns=%lld\r\n", userHead->nNanoSecond);
        }
    }

    uint8_t serial_num = 0;
    uint8_t send_frame[sizeof(DeviceInfo) + sizeof(SubDevicelnfo) * SUBDEV_NUM_MAX];
    uint32_t send_len = 0;

    // 发送数据
    // IdaGetDiskSpaceKB(&g_dev_info.fTotalDiskSapce, &g_dev_info.fFreeDiskSpace);
    /* 不在连接热路径里跑 test_filesystem()：它会同步做 mkdir/写读测试 +
     * RecordDataFiles 全目录逐文件打印 + f_getfree，eMMC 上可达数秒，
     * 把 0x1004 应答拖过 PC 工程控制面板 ensureConnected 的 2s 等待窗
     * （透传模式下 RUN 必现"设备连接超时"）。开机自检 ida_config.c 仍保留。
     * 另：其几十条 usb_printf 还会灌进透传链路污染 PC 帧流。 */
    build_device_report_payload(send_frame, &send_len);
    FrameHeadInfo frame_head = create_default_frame_head(serial_num);
    UserDataHeadInfo user_head = create_user_data_head(DVS_INIT_CONNECT_OK,
                                                       SOURCE_TYPE_WITH_DATAS,
                                                       DESTINATION_ARM_TO_PC,
                                                       send_len);
    uint32_t packet_len = 0;
    pack_data(send_frame, send_len, &user_head, &frame_head, &packet_len);
    return packet_len;
}

// 处理PC->ARM的DVS_INIT_DISCONNECT事件
static uint32_t USB_Disconnect_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)data_in;
    (void)data_len;
    (void)frame_head;
    (void)user_head;

    // 如果正在运行，先停止采集
    if (g_IdaSystemStatus.st_dev_run.run_flag == 1)
    {
        g_IdaSystemStatus.st_dev_run.run_flag = 0;
        AdcCollectorContrl(g_IdaSystemStatus.st_dev_run.run_flag);
        AdcCbClear();
        usb_printf("[CollectChCfg] Acquisition stopped for reconfiguration\r\n");
    }
    
    g_IdaSystemStatus.st_dev_link.link_status = USB_DISCONNECTED;

    return PackReplyWithoutDatas(DVS_INIT_DISCONNECT_OK);
}

// 处理PC->ARM的DVS_INIT_DEVCONFIG_UPDATE_Done事件
static uint32_t USB_DevConfig_Done(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)frame_head;
    (void)user_head;

    if (data_len != sizeof(DeviceDetailInfo))
    {
        return PackReplyWithoutDatas(DVS_INIT_DEVCONFIG_UPDATE_Done_OK);
    }
    DeviceDetailInfo *dev_detail = (DeviceDetailInfo *)data_in;
    // 拷贝对应字段
    device_info_update_from_detail(dev_detail);
    (void)device_info_save_to_bin(&g_dev_info);
    device_info_print_detail("DeviceInfo-Update");

    return PackReplyWithoutDatas(DVS_INIT_DEVCONFIG_UPDATE_Done_OK);
}

static uint32_t USB_SubDevConfig_Update(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)frame_head;

    uint8_t addr;
    uint32_t start_tick;
    uint8_t frame[RS485_RX_BUF_LEN];
    uint16_t frame_len;
    int8_t ret;
    int32_t result_code = -1;

    if (data_len != sizeof(SubDevicelnfo))
    {
        usb_printf("USB_SubDevConfig_Update err: data_len=%lu, expected=%lu\n", (unsigned long)data_len, (unsigned long)sizeof(SubDevicelnfo));
        FrameHeadInfo reply_frame_head = create_default_frame_head(0);
        UserDataHeadInfo reply_user_head = create_user_data_head(DVS_INIT_SUB_DEVCONFIG_UPDATE_Done_OK,
                                                                 SOURCE_TYPE_NO_DATA,
                                                                 DESTINATION_ARM_TO_PC,
                                                                 0);
        reply_user_head.nParameters0 = -1;

        uint32_t packet_len = 0;
        pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
        return packet_len;
    }

    addr = (uint8_t)user_head->nParameters0;
    if ((addr < RS485_SLAVE_ADDR_MIN) || (addr > RS485_SLAVE_ADDR_MAX))
    {
        usb_printf("USB_SubDevConfig_Update err: invalid addr=%d\n", addr);
        FrameHeadInfo reply_frame_head = create_default_frame_head(0);
        UserDataHeadInfo reply_user_head = create_user_data_head(DVS_INIT_SUB_DEVCONFIG_UPDATE_Done_OK,
                                                                 SOURCE_TYPE_NO_DATA,
                                                                 DESTINATION_ARM_TO_PC,
                                                                 0);
        reply_user_head.nParameters0 = -1;

        uint32_t packet_len = 0;
        pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
        return packet_len;
    }

    const SubDevicelnfo *sub_info = (const SubDevicelnfo *)data_in;

    usb_printf("USB_SubDevConfig_Update addr:%d \n", addr);
    rs485_subdev_clear_write_ack(addr);
    ret = rs485_send_frame(addr, DEVINFO_WRITE_REQ, (const uint8_t *)sub_info, sizeof(SubDevicelnfo));
    if (ret != 0)
    {
        usb_printf("USB_SubDevConfig_Update err: rs485_send_frame failed, ret=%d\n", ret);
        result_code = -1;
    }
    else
    {
        start_tick = HAL_GetTick();
        while ((HAL_GetTick() - start_tick) < RS485_STARTUP_SCAN_INTERVAL_MS)
        {
            if (rs485_read_raw_frame(frame, sizeof(frame), &frame_len) == 0)
            {
                rs485_parse_frame(frame, frame_len);
            }
            if (rs485_subdev_get_write_ack(addr) != 0U)
            {
                usb_printf("USB_SubDevConfig_Update ok: write ack received, addr=%d\n", addr);
                result_code = 0;
                break;
            }
        }
        if (result_code != 0)
        {
            usb_printf("USB_SubDevConfig_Update err: timeout, no write ack, addr=%d\n", addr);
            result_code = -2;
        }
    }

    FrameHeadInfo reply_frame_head = create_default_frame_head(0);
    UserDataHeadInfo reply_user_head = create_user_data_head(DVS_INIT_SUB_DEVCONFIG_UPDATE_Done_OK,
                                                             SOURCE_TYPE_NO_DATA,
                                                             DESTINATION_ARM_TO_PC,
                                                             0);
    reply_user_head.nParameters0 = result_code;

    uint32_t packet_len = 0;
    pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
    return packet_len;
}

static uint32_t USB_SubDevConfig_Read(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)data_in;
    (void)data_len;
    (void)frame_head;

    uint8_t addr;
    uint32_t start_tick;
    uint8_t frame[RS485_RX_BUF_LEN];
    uint16_t frame_len;
    int8_t ret;
    int32_t result_code = -1;
    SubDevicelnfo read_info;

    addr = (uint8_t)user_head->nParameters0;
    if ((addr < RS485_SLAVE_ADDR_MIN) || (addr > RS485_SLAVE_ADDR_MAX))
    {
        usb_printf("USB_SubDevConfig_Read err: invalid addr=%d\n", addr);
        FrameHeadInfo reply_frame_head = create_default_frame_head(0);
        UserDataHeadInfo reply_user_head = create_user_data_head(DVS_INIT_SUB_DEVCONFIG_READ_Done_OK,
                                                                 SOURCE_TYPE_NO_DATA,
                                                                 DESTINATION_ARM_TO_PC,
                                                                 0);
        reply_user_head.nParameters0 = -1;

        uint32_t packet_len = 0;
        pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
        return packet_len;
    }

    usb_printf("USB_SubDevConfig_Read addr:%d \n", addr);
    g_subdev_valid[addr - 1U] = 0U;
    ret = rs485_send_frame(addr, DEVINFO_READ_REQ, NULL, 0);
    if (ret != 0)
    {
        usb_printf("USB_SubDevConfig_Read err: rs485_send_frame failed, ret=%d\n", ret);
        result_code = -1;
    }
    else
    {
        start_tick = HAL_GetTick();
        while ((HAL_GetTick() - start_tick) < RS485_STARTUP_SCAN_INTERVAL_MS)
        {
            if (rs485_read_raw_frame(frame, sizeof(frame), &frame_len) == 0)
            {
                rs485_parse_frame(frame, frame_len);
            }
            if (g_subdev_valid[addr - 1U] != 0U)
            {
                usb_printf("USB_SubDevConfig_Read ok: read ack received, addr=%d\n", addr);
                result_code = 0;
                break;
            }
        }
        if (result_code != 0)
        {
            usb_printf("USB_SubDevConfig_Read err: timeout, no read ack, addr=%d\n", addr);
            result_code = -2;
        }
    }

    if (result_code == 0)
    {
        memcpy(&read_info, &g_SubDevicelnfo[addr - 1U], sizeof(SubDevicelnfo));
        FrameHeadInfo reply_frame_head = create_default_frame_head(0);
        UserDataHeadInfo reply_user_head = create_user_data_head(DVS_INIT_SUB_DEVCONFIG_READ_Done_OK,
                                                                 SOURCE_TYPE_WITH_DATAS,
                                                                 DESTINATION_ARM_TO_PC,
                                                                 sizeof(SubDevicelnfo));
        reply_user_head.nParameters0 = 0;

        uint32_t packet_len = 0;
        pack_data((uint8_t *)&read_info, sizeof(SubDevicelnfo), &reply_user_head, &reply_frame_head, &packet_len);
        return packet_len;
    }
    else
    {
        FrameHeadInfo reply_frame_head = create_default_frame_head(0);
        UserDataHeadInfo reply_user_head = create_user_data_head(DVS_INIT_SUB_DEVCONFIG_READ_Done_OK,
                                                                 SOURCE_TYPE_NO_DATA,
                                                                 DESTINATION_ARM_TO_PC,
                                                                 0);
        reply_user_head.nParameters0 = result_code;

        uint32_t packet_len = 0;
        pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
        return packet_len;
    }
}

static uint32_t USB_SubDevId_Update(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)frame_head;
    (void)data_in;
    (void)data_len;

    uint8_t addr;
    uint32_t start_tick;
    uint8_t frame[RS485_RX_BUF_LEN];
    uint16_t frame_len;
    int8_t ret;
    int32_t result_code = -1;
    SubDevicelnfo sub_info;

    addr = (uint8_t)user_head->nParameters0;
    if ((addr < RS485_SLAVE_ADDR_MIN) || (addr > RS485_SLAVE_ADDR_MAX))
    {
        usb_printf("USB_SubDevId_Update err: invalid addr=%d\n", addr);
        FrameHeadInfo reply_frame_head = create_default_frame_head(0);
        UserDataHeadInfo reply_user_head = create_user_data_head(DVS_INIT_SUB_ID_UPDATE_Done_OK,
                                                                 SOURCE_TYPE_NO_DATA,
                                                                 DESTINATION_ARM_TO_PC,
                                                                 0);
        reply_user_head.nParameters0 = -1;

        uint32_t packet_len = 0;
        pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
        return packet_len;
    }

    if (g_subdev_valid[addr - 1U] == 0U)
    {
        usb_printf("USB_SubDevId_Update err: subdev addr=%d not valid\n", addr);
        FrameHeadInfo reply_frame_head = create_default_frame_head(0);
        UserDataHeadInfo reply_user_head = create_user_data_head(DVS_INIT_SUB_ID_UPDATE_Done_OK,
                                                                 SOURCE_TYPE_NO_DATA,
                                                                 DESTINATION_ARM_TO_PC,
                                                                 0);
        reply_user_head.nParameters0 = -1;

        uint32_t packet_len = 0;
        pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
        return packet_len;
    }

    memcpy(&sub_info, &g_SubDevicelnfo[addr - 1U], sizeof(SubDevicelnfo));
    sub_info.SlotId = user_head->nParameters1;

    usb_printf("USB_SubDevId_Update addr:%d, new SlotId:%d\n", addr, sub_info.SlotId);
    rs485_subdev_clear_write_ack(addr);
    ret = rs485_send_frame(addr, DEVINFO_WRITE_REQ, (const uint8_t *)&sub_info, sizeof(SubDevicelnfo));
    if (ret != 0)
    {
        usb_printf("USB_SubDevId_Update err: rs485_send_frame failed, ret=%d\n", ret);
        result_code = -1;
    }
    else
    {
        start_tick = HAL_GetTick();
        while ((HAL_GetTick() - start_tick) < RS485_STARTUP_SCAN_INTERVAL_MS)
        {
            if (rs485_read_raw_frame(frame, sizeof(frame), &frame_len) == 0)
            {
                rs485_parse_frame(frame, frame_len);
            }
            if (rs485_subdev_get_write_ack(addr) != 0U)
            {
                usb_printf("USB_SubDevId_Update ok: write ack received, addr=%d\n", addr);
                result_code = 0;
                break;
            }
        }
        if (result_code != 0)
        {
            usb_printf("USB_SubDevId_Update err: timeout, no write ack, addr=%d\n", addr);
            result_code = -2;
        }
    }

    FrameHeadInfo reply_frame_head = create_default_frame_head(0);
    UserDataHeadInfo reply_user_head = create_user_data_head(DVS_INIT_SUB_ID_UPDATE_Done_OK,
                                                             SOURCE_TYPE_NO_DATA,
                                                             DESTINATION_ARM_TO_PC,
                                                             0);
    reply_user_head.nParameters0 = result_code;

    uint32_t packet_len = 0;
    pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
    return packet_len;
}

// 处理PC->ARM的DVSARM_CSP_START事件
static uint32_t USB_CollectChCfg_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)frame_head;
    (void)user_head;

    // 判断是否是离线模式，如果是离线模式直接返回错误
    if (g_offline_mode == 1)
    {
        usb_printf("[CollectChCfg] Rejected: device is in offline mode\r\n");
        return PackReplyWithoutDatasParam(DVSARM_CSP_START_OK, -1);
    }

    // 如果正在运行，先停止采集
    if (g_IdaSystemStatus.st_dev_run.run_flag == 1)
    {
        g_IdaSystemStatus.st_dev_run.run_flag = 0;
        AdcCollectorContrl(g_IdaSystemStatus.st_dev_run.run_flag);
        AdcCbClear();
        usb_printf("[CollectChCfg] Acquisition stopped for reconfiguration\r\n");
    }

    int userDataLoc = 0;

    // ---------------- 解析ChannelTableHeader ----------------
    if (data_len < userDataLoc + sizeof(ChannelTableHeader))
    {
        usb_printf("parseData_DVS_RUN userData too short for ChannelTableHeader \n");
        return 0;
    }

    const ChannelTableHeader *channelTableHeader = (const ChannelTableHeader *)(data_in + userDataLoc);

    usb_printf("nTotalChannelNum:%d\n", channelTableHeader->nTotalChannelNum);
    usb_printf("fHardwareSampleRate:%d\n", channelTableHeader->fHardwareSampleRate);
    usb_printf("nFlagIntDiff:%d\n", channelTableHeader->nFlagIntDiff);

    userDataLoc += sizeof(ChannelTableHeader);

    /* 通道数上限保护：防止上位机下发异常通道数时越界读 ChannelTableElem、
     * 越界写 g_enabled_chs[]，导致内存被踩后 HardFault/卡死。 */
    if ((channelTableHeader->nTotalChannelNum <= 0) ||
        (channelTableHeader->nTotalChannelNum > ADC_CH_TOTAL))
    {
        usb_printf("[CollectCfg] rejected: invalid nTotalChannelNum=%d (max %u)\r\n",
                   (int)channelTableHeader->nTotalChannelNum,
                   (unsigned int)ADC_CH_TOTAL);
        return PackReplyWithoutDatasParam(DVSARM_CSP_START_OK, -1);
    }

    // ---------------------通道信息----------------------------
    if (data_len < userDataLoc + (sizeof(ChannelTableElem) * channelTableHeader->nTotalChannelNum))
    {
        usb_printf("parseData_DVS_RUN userData too short for ChannelTableElem \n");
        return 0;
    }

    const ChannelTableElem *channelTableElem = (const ChannelTableElem *)(data_in + userDataLoc);

    for (size_t i = 0; i < channelTableHeader->nTotalChannelNum; i++)
    {
        usb_printf("ChannelTableElem nChannelID:%d\n", channelTableElem[i].nChannelID);

        usb_printf("ChannelTableElem nInputRange:%d\n", channelTableElem[i].nInputRange);

        usb_printf("ChannelTableElem nGroupID:%d\n", channelTableElem[i].nGroupID);
    }

    userDataLoc += (sizeof(ChannelTableElem) * channelTableHeader->nTotalChannelNum);

    g_ch_enable_mask = 0;
    g_enabled_ch_cnt = 0;
    memset(g_spi_adc_cnt, 0, sizeof(g_spi_adc_cnt));

    for (size_t i = 0; i < channelTableHeader->nTotalChannelNum; i++)
    {
        int32_t ch_id = channelTableElem[i].nChannelID;
        if (channelTableElem[0].nChannelID == 1)
            ch_id -= 1;

        if (ch_id >= 0 && ch_id < ADC_CH_TOTAL)
        {
            g_ch_enable_mask |= (1u << ch_id);
            if (g_enabled_ch_cnt < ADC_CH_TOTAL)
            {
                g_enabled_chs[g_enabled_ch_cnt++] = (uint8_t)ch_id; // 按上位机顺序记录
            }

            uint8_t spi_idx = ch_id % SPI_NUM;
            uint8_t adc_pos = ch_id / SPI_NUM;
            if ((adc_pos + 1) > g_spi_adc_cnt[spi_idx])
                g_spi_adc_cnt[spi_idx] = adc_pos + 1;
        }
    }

    // g_spi_adc_cnt[0] = 1;
    // g_spi_adc_cnt[1] = 1;
    // g_spi_adc_cnt[2] = 1;

    usb_printf("spi_adc_cnt: [%d, %d, %d]  mask=0x%06lX\n",
               g_spi_adc_cnt[0], g_spi_adc_cnt[1], g_spi_adc_cnt[2],
               g_ch_enable_mask);

    // // ---------------------设备详细信息----------------------------
    // if (data_len < userDataLoc + sizeof(DeviceDetailInfo))
    // {
    //     usb_printf("parseData_DVS_RUN userData too short for DeviceDetailInfo\n");
    //     return false;
    // }

    // const DeviceDetailInfo *dviceDetailInfo = (DeviceDetailInfo *)(data_in + userDataLoc);

    // usb_printf("dviceDetailInfo.SystemID:%d\n", dviceDetailInfo->SystemID);

    // userDataLoc += sizeof(DeviceDetailInfo);

    // // ---------------------全局信息-----------------------------

    // if (data_len < userDataLoc + sizeof(DSAGlobalParams))
    // {
    //     usb_printf("parseData_DVS_RUN userData too short for DSAGlobalParams\n");
    //     return false;
    // }

    // const DSAGlobalParams *dsaGlobalParams = (DSAGlobalParams *)(data_in + userDataLoc);

    // usb_printf("nBlockSize: %d\n", dsaGlobalParams->nBlockSize);
    // usb_printf("nOverlapRatio: %d\n", dsaGlobalParams->nOverlapRatio);

    // userDataLoc += sizeof(DSAGlobalParams);
    // //------------------------------------------------------

    uint32_t sample_rate = 0;
    for (uint8_t i = 0; i < (uint8_t)g_ida_ch_rate_count; i++)
    {
        if (channelTableHeader->fHardwareSampleRate == g_ida_ch_rate[i].ch_cfg_value)
        {
            sample_rate = g_ida_ch_rate[i].ch_cfg_value;
            break;
        }
    }

    // if (sample_rate > 51200)
    // {
    //     sample_rate = 51200;
    // }

    usb_printf("sample_rate:%d", sample_rate);

    if (sample_rate > 0)
    {
        uint32_t requested_rate = sample_rate;
        AdcCollectMode mode;

        sample_rate = AdcCollectorMatchSampleRate(sample_rate, g_enabled_ch_cnt);
        if (sample_rate == 0U)
        {
            usb_printf("[CollectCfg] rejected: enable_cnt=%u requested=%lu exceeds budget (max_ch=%u @ this rate)\r\n",
                       (unsigned int)g_enabled_ch_cnt,
                       (unsigned long)requested_rate,
                       (unsigned int)AdcCollectorMaxChannelsForRate(requested_rate));
            return PackReplyWithoutDatasParam(DVSARM_CSP_START_OK, -1);
        }

        mode = AdcCollectorSelectMode(sample_rate);
        usb_printf("[CollectCfg] enable_cnt=%u mask=0x%06lX spi_adc_cnt=[%u,%u,%u] requested=%lu actual=%lu mode=%s\r\n",
                   (unsigned int)g_enabled_ch_cnt,
                   (unsigned long)g_ch_enable_mask,
                   (unsigned int)g_spi_adc_cnt[0],
                   (unsigned int)g_spi_adc_cnt[1],
                   (unsigned int)g_spi_adc_cnt[2],
                   (unsigned long)requested_rate,
                   (unsigned long)sample_rate,
                   (mode == ADC_COLLECT_MODE_DMA) ? "DMA" : "POLL");
        CfgAdcSampleRate(sample_rate);

        /* ---------- 配置桥路子设备 ---------- */
        {
            int8_t bridge_ret;
            bridge_ret = bridge_config_all_subdevs(channelTableElem, channelTableHeader->nTotalChannelNum, sample_rate);
            if (bridge_ret != 0)
            {
                usb_printf("[CollectCfg] Bridge subdev config failed, ret=%d\r\n", bridge_ret);
                /* 桥路配置失败不阻塞采集启动，仅记录日志 */
            }
            else
            {
                usb_printf("[CollectCfg] Bridge subdev config success\r\n");
            }
        }
        /* ----------------------------------- */

        g_IdaSystemStatus.st_dev_run.run_flag = 1;
        AdcCollectorContrl(g_IdaSystemStatus.st_dev_run.run_flag);
        usb_printf("[CollectCfg] acquisition started\r\n");
    }

    return PackReplyWithoutDatas(DVSARM_CSP_START_OK);
}

// 处理PC->ARM的DVSARM_RUN事件
static uint32_t USB_Run_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)data_in;
    (void)data_len;
    (void)frame_head;
    (void)user_head;

    /* 透传排障日志：确认 RUN(0x20001) 确实到达并处理（TX 忙时本条会被丢弃，无副作用） */
    usb_printf("[Run] DVSARM_RUN received -> RUN_OK\r\n");
    return PackReplyWithoutDatas(DVSARM_RUN_OK);
}
// 处理PC->ARM的DVSARM_STOP事件
static uint32_t USB_Stop_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)data_in;
    (void)data_len;
    (void)frame_head;
    (void)user_head;

    uint32_t packet_len = 0;

    g_IdaSystemStatus.st_dev_run.run_flag = 0;
    AdcCollectorContrl(g_IdaSystemStatus.st_dev_run.run_flag);
    AdcCbClear();

    return PackReplyWithoutDatas(DVSARM_STOP_OK);
}

// 处理PC->ARM的DVS_CSP_OFFLINE_SETCONFIG_OK事件
static uint32_t USB_OfflineCfg_Reply(uint8_t *data_in, uint32_t data_len,
                                     FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)frame_head;
    (void)user_head;

    int32_t ret = RET_OK;

    if (data_len == 0)
    {
        ret = clear_file_content(OFFLINE_SCHEDULE_FILE);
        if (ret != RET_OK)
            usb_printf("Failed to clear offline config file: %d\n", ret);
    }
    else
    {
        FIL fil;
        UINT bw;
        FRESULT fres;

        fres = f_open(&fil, OFFLINE_SCHEDULE_FILE, FA_CREATE_ALWAYS | FA_WRITE);
        if (fres != FR_OK)
        {
            usb_printf("f_open '%s' failed: %d\n", OFFLINE_SCHEDULE_FILE, fres);
            ret = -1;
        }
        else
        {
            fres = f_write_dma_safe(&fil, data_in, data_len, &bw);
            if (fres != FR_OK || bw != data_len) // 原代码未校验 bw
            {
                usb_printf("f_write failed: res=%d written=%u expected=%u\n",
                           fres, bw, data_len);
                ret = -1;
            }
            else
            {
                usb_printf("f_write '%s' ok, %u bytes written\n",
                           OFFLINE_SCHEDULE_FILE, bw);
            }

            fres = f_close(&fil); // 原代码未检查返回值
            if (fres != FR_OK)
            {
                usb_printf("f_close failed: %d\n", fres);
                ret = -1;
            }
        }
    }

    // 构造应答帧
    FrameHeadInfo reply_frame_head = create_default_frame_head(0);
    UserDataHeadInfo reply_user_head = {0};
    reply_user_head.nIsValidFlag = 0x12345678;
    reply_user_head.nEventID = DVS_CSP_OFFLINE_SETCONFIG_OK;
    reply_user_head.nSourceType = SOURCE_TYPE_NO_DATA;
    reply_user_head.nDestinationID = DESTINATION_ARM_TO_PC;
    reply_user_head.nDataLength = 0;
    reply_user_head.nNanoSecond = SoftTimeGetEpochNanosecond();
    reply_user_head.nParameters0 = (ret != RET_OK) ? -1 : RET_OK;

    uint32_t packet_len = 0;
    pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
    return packet_len;
}

// 处理PC->ARM的DVS_INIT_ARM_UPGRADE_REQ_OK事件
static uint32_t USB_Upgrad_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)data_in;
    (void)data_len;
    (void)frame_head;
    (void)user_head;

    FrameHeadInfo reply_frame_head = create_default_frame_head(0);
    UserDataHeadInfo reply_user_head = {0};
    reply_user_head.nIsValidFlag = 0x12345678;
    reply_user_head.nEventID = DVS_INIT_ARM_UPGRADE_REQ_OK;
    reply_user_head.nSourceType = SOURCE_TYPE_NO_DATA;
    reply_user_head.nDestinationID = DESTINATION_ARM_TO_PC;
    reply_user_head.nDataLength = 0;
    reply_user_head.nNanoSecond = SoftTimeGetEpochNanosecond();
    reply_user_head.nParameters0 = 1;

    uint32_t packet_len = 0;
    pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
    g_IdaSystemStatus.st_dev_mode.reset_all_flag = 1; // ready to restart
    g_reset_time = SoftTimeGetEpochNanosecond();

    NVIC_SystemReset();

    return packet_len;
}

void transpose(short src[BLOCK_LEN][SPI_NUM], short dst[SPI_NUM][BLOCK_LEN])
{
    for (int i = 0; i < BLOCK_LEN; i++)
    {
        dst[0][i] = src[i][0];
        dst[1][i] = src[i][1];
        dst[2][i] = src[i][2];
    }
}
// 处理PC->ARM的DVSARM_DISPNEXT_OK事件
// static uint32_t USB_Display_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
// {
//     (void)data_in;
//     (void)data_len;
//     (void)frame_head;
//     (void)user_head;

//     static uint32_t frame_num = 0;
//     uint32_t cb_len = SPI_NUM * ADC_DATA_LEN * SPI_CH_ADC_MAX * BLOCK_LEN;
//     short send_data[BLOCK_LEN][SPI_NUM];
//     struct UserData user_data;

//     if (cb_size(g_cb_adc) < cb_len)
//     {
//         return NULL;
//     }

//     frame_num++;

//     //    ArmBackFrameHeader data_head;
//     user_data.data_head.nVersion = 0x12345678;
//     user_data.data_head.nDataSource = 0;
//     user_data.data_head.nFrameChCount = SPI_NUM;
//     user_data.data_head.nFrameLen = BLOCK_LEN;
//     user_data.data_head.nTotalFrameNum = frame_num;
//     user_data.data_head.nCurNs = dwt_get_ns();

//     //    memset(send_data, 0, sizeof(send_data));
//     //    memcpy(send_data, &data_head, sizeof(data_head));
//     cb_read(g_cb_adc, (char *)send_data, cb_len);
//     transpose(send_data, user_data.send_frame);

//     uint32_t send_len = sizeof(user_data);

//     FrameHeadInfo reply_frame_head = create_default_frame_head(frame_num);

//     UserDataHeadInfo reply_user_head = create_user_data_head(DVSARM_DISPNEXT_OK,
//                                                              SOURCE_TYPE_WITH_DATAS,
//                                                              DESTINATION_ARM_TO_PC,
//                                                              send_len);
//     uint32_t packet_len = 0;
//     pack_data((uint8_t *)&user_data, send_len, &reply_user_head, &reply_frame_head, &packet_len);

//     return packet_len;
// }

volatile uint32_t g_usb_disp_block_cnt = 0U;    /* 已发出的数据块数（每块 BLOCK_LEN 点/通道） */
volatile uint32_t g_usb_disp_notready_cnt = 0U; /* 因 cb 不足一整块而跳过的次数 */

static uint32_t USB_Display_Reply(uint8_t *data_in, uint32_t data_len,
                                  FrameHeadInfo *frame_head,
                                  UserDataHeadInfo *user_head)
{
    (void)data_in;
    (void)data_len;
    (void)frame_head;
    (void)user_head;

    static uint32_t frame_num = 0;
    const uint32_t cb_needed = BLOCK_LEN * ADC_DATA_LEN;

    // 没有配置通道则直接返回
    if (g_enabled_ch_cnt == 0)
    {
        return 0;
    }

    /* 上一帧 12KB 数据仍在途时直接跳过本圈，不阻塞等 200ms：
     * 主机端读得慢时（如 24ch@102400 超出 USB 带宽）cb 只会溢出丢点，
     * 主循环仍可继续响应停止/配置命令，不会表现为固件卡死。 */
    if (usbd_cdc_tx_busy() != 0U)
    {
        g_usb_disp_notready_cnt++;
        return 0;
    }

    // 所有配置通道必须全部就绪，否则等下一次
    for (uint8_t i = 0; i < g_enabled_ch_cnt; i++)
    {
        uint8_t ch = g_enabled_chs[i];
        if (!g_cb_ch[ch] || cb_size(g_cb_ch[ch]) < (int)cb_needed)
        {
            g_usb_disp_notready_cnt++;
            return 0; // 有通道未就绪，本次不发
        }
    }

    /* 填充帧头 */
    struct UserData *user_data = g_user_data;

    frame_num++;
    user_data->data_head.nVersion = 0x12345678;
    user_data->data_head.nDataSource = 0;
    user_data->data_head.nFrameChCount = g_enabled_ch_cnt; // 固定值
    user_data->data_head.nFrameLen = BLOCK_LEN;
    user_data->data_head.nTotalFrameNum = frame_num;
    user_data->data_head.nCurNs = SoftTimeGetEpochNanosecond();

    // cb_read 之前加
    // usb_printf("frame=%lu cb0_size=%d overflow=%lu\n",
    //            frame_num,
    //            cb_size(g_cb_ch[g_enabled_chs[0]]),
    //            g_cb_overflow_cnt);

    /* 按配置顺序读取，与上位机通道顺序一致 */
    for (uint8_t n = 0; n < g_enabled_ch_cnt; n++)
    {
        uint8_t ch = g_enabled_chs[n];
        cb_read(g_cb_ch[ch], (char *)user_data->send_frame[n], cb_needed);
    }

    // USB_Display_Reply 里，cb_read 之后加：
    // usb_printf("ch0 pt0=%d pt1=%d pt2=%d pt3=%d pt4=%d\n",
    //            ((int16_t *)user_data.send_frame[0])[0],
    //            ((int16_t *)user_data.send_frame[0])[1],
    //            ((int16_t *)user_data.send_frame[0])[2],
    //            ((int16_t *)user_data.send_frame[0])[3],
    //            ((int16_t *)user_data.send_frame[0])[4]);

    // usb_printf("ch0 pt252=%d pt253=%d pt254=%d pt255=%d\n",
    //            ((int16_t *)user_data.send_frame[0])[252],
    //            ((int16_t *)user_data.send_frame[0])[253],
    //            ((int16_t *)user_data.send_frame[0])[254],
    //            ((int16_t *)user_data.send_frame[0])[255]);

    uint32_t send_len = sizeof(ArmBackFrameHeader) +
                        (uint32_t)g_enabled_ch_cnt * BLOCK_LEN * sizeof(short);

    FrameHeadInfo reply_frame_head = create_default_frame_head(frame_num);
    UserDataHeadInfo reply_user_head = create_user_data_head(
        DVSARM_DISPNEXT_OK, SOURCE_TYPE_WITH_DATAS, DESTINATION_ARM_TO_PC, send_len);

    uint32_t packet_len = 0;
    pack_data((uint8_t *)user_data, send_len,
              &reply_user_head, &reply_frame_head, &packet_len);
    g_usb_disp_block_cnt++;

    return packet_len;
}

// 处理PC->ARM的DVSARM_DISPNEXT_OK事件，循环发送数据
void USB_Display_All(uint32_t run_flag)
{
    // usb_printf("DisplayAll: run=%lu offline=%d record=%d\n",
    //            run_flag,
    //            g_IdaSystemStatus.st_dev_offline.start_flag,
    //            g_IdaSystemStatus.st_dev_record.record_status);

    // 离线计划运行中，禁止发送
    if (g_IdaSystemStatus.st_dev_offline.start_flag == 1)
        return;

    // 互斥处理：离线记录时不能发送
    if (g_IdaSystemStatus.st_dev_record.record_status == RECORD_RUN)
    {
        // 正在记录，禁止发送
        return;
    }

    if (run_flag)
    {
        FrameHeadInfo reply_frame_head = create_default_frame_head(0);
        UserDataHeadInfo reply_user_head = {0};
        USB_Display_Reply(NULL, 0, &reply_frame_head, &reply_user_head);
    }
}
// 处理PC->ARM的DVS_FILE_GET_FILELIST_OK事件
static uint32_t USB_GetFilelist(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)data_in;
    (void)data_len;
    (void)frame_head;
    (void)user_head;

#define FILELIST_BUFFER_SIZE (128 * 1024) // 16KB缓冲区，实际使用中可根据需求调整

    // 使用动态内存分配
    uint8_t *user_data = (uint8_t *)mymalloc(SRAMEX, FILELIST_BUFFER_SIZE);
    if (user_data == NULL)
    {
        usb_printf("[GetFilelist] ERROR: Memory allocation failed\n");
        // 返回错误回复
        FrameHeadInfo reply_frame_head = create_default_frame_head(0);
        UserDataHeadInfo reply_user_head = create_user_data_head(DVS_FILE_GET_FILELIST_OK,
                                                                 SOURCE_TYPE_NO_DATA,
                                                                 DESTINATION_ARM_TO_PC,
                                                                 0);
        uint32_t packet_len = 0;
        pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
        return packet_len;
    }

    uint32_t send_len = 0;

    // 初始化缓冲区
    memset(user_data, 0, FILELIST_BUFFER_SIZE);

    /* todo : get_file_list_by_extension*/
    FileList_t file_list = {0};
    int8_t ret;
    char date_time_buf[20];

    // 获取0:/data目录下的.txt文件列表，最多10个
    ret = get_file_list_by_extension("0:/RecordDataFiles", ".rec", &file_list, 1000);

    if (ret == 0 && file_list.count > 0)
    {
        usb_printf("Found %d files:\n", file_list.count);

        for (uint32_t i = 0; i < file_list.count; i++)
        {
            // 检查缓冲区是否足够
            uint32_t used_len = strlen((const char *)user_data);
            uint32_t remaining = FILELIST_BUFFER_SIZE - used_len - 1;

            // 格式化日期时间
            format_date_time(file_list.files[i].create_date,
                             file_list.files[i].create_time,
                             date_time_buf, sizeof(date_time_buf));

            // 估算需要空间（路径+分隔符+数字+日期+分隔符）
            uint32_t needed = strlen(file_list.files[i].path) + strlen(date_time_buf) + 50;

            if (remaining < needed)
            {
                usb_printf("Buffer exhausted at file %u\n", i);
                break;
            }

            // 打印文件信息
            usb_printf("File %d:\n", i + 1);
            usb_printf("  Path: %s\n", file_list.files[i].path);
            usb_printf("  Size: %u bytes\n", file_list.files[i].size);
            usb_printf("  Created: %s\n", date_time_buf);
            usb_printf("\n");

            // 使用安全的字符串操作
            strncat((char *)user_data, file_list.files[i].path, remaining);
            remaining = FILELIST_BUFFER_SIZE - strlen((const char *)user_data) - 1;

            strncat((char *)user_data, ",", remaining);
            remaining = FILELIST_BUFFER_SIZE - strlen((const char *)user_data) - 1;

            strncat((char *)user_data, date_time_buf, remaining);
            remaining = FILELIST_BUFFER_SIZE - strlen((const char *)user_data) - 1;

            strncat((char *)user_data, ",", remaining);
            remaining = FILELIST_BUFFER_SIZE - strlen((const char *)user_data) - 1;

            char str[16];
            snprintf(str, sizeof(str), "%u", file_list.files[i].size);
            strncat((char *)user_data, str, remaining);
            remaining = FILELIST_BUFFER_SIZE - strlen((const char *)user_data) - 1;

            strncat((char *)user_data, "|", remaining);
        }

        // 释放文件列表
        free_file_list(&file_list);
    }
    else
    {
        usb_printf("Failed to get file list: ret=%d, count=%d\n", ret,
                   (ret == 0 ? file_list.count : 0));
        snprintf((char *)user_data, FILELIST_BUFFER_SIZE, "ERROR:GetListFailed");
    }

    send_len = strlen((const char *)user_data);

    FrameHeadInfo reply_frame_head = create_default_frame_head(0);

    UserDataHeadInfo reply_user_head = create_user_data_head(DVS_FILE_GET_FILELIST_OK,
                                                             SOURCE_TYPE_WITH_DATAS,
                                                             DESTINATION_ARM_TO_PC,
                                                             send_len);

    uint32_t packet_len = 0;
    pack_data((uint8_t *)user_data, send_len, &reply_user_head, &reply_frame_head, &packet_len);

    // 释放动态分配的内存
    myfree(SRAMEX, user_data);

#undef FILELIST_BUFFER_SIZE

    return packet_len;
}

// 处理PC->ARM的DVS_FILE_DELETE_OK事件
static uint32_t USB_DeleteFile(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)user_head;

    int32_t ret = RET_OK;
    FRESULT fres = FR_OK;
    FILINFO finfo = {0};
    char file_path[256] = {0};
    uint64_t op_time_start = 0;
    FrameHeadInfo reply_frame_head;
    UserDataHeadInfo reply_user_head;
    uint32_t packet_len = 0;

    // 参数验证
    if (data_in == NULL || data_len == 0 || data_len > 255)
    {
        usb_printf("[DeleteFile] ERROR: Invalid input (data_len=%u)\r\n", data_len);
        ret = -1;
        goto send_reply;
    }

    // 文件路径处理（确保以null终止）
    memcpy(file_path, data_in, data_len);
    file_path[data_len] = '\0';

    // 检查文件路径是否合法（防止路径遍历攻击）
    if (strlen(file_path) == 0)
    {
        usb_printf("[DeleteFile] ERROR: Invalid/empty path (path=%s)\r\n", file_path);
        ret = -2;
        goto send_reply;
    }

    // 检查路径格式（至少包含 'X:' 盘符）
    if (strlen(file_path) < 2 || file_path[1] != ':')
    {
        usb_printf("[DeleteFile] ERROR: Invalid path format (path=%s)\r\n", file_path);
        ret = -2;
        goto send_reply;
    }

    // 防止删除受保护的关键文件
    if (strstr(file_path, "DeviceInfo.ini") != NULL ||
        strstr(file_path, "OfflineCfgSchedule.txt") != NULL)
    {
        usb_printf("[DeleteFile] ERROR: Protected file (path=%s)\r\n", file_path);
        ret = -7;
        goto send_reply;
    }

    op_time_start = SoftTimeGetEpochNanosecond();
    usb_printf("[DeleteFile] START: path=%s\r\n", file_path);

    // 验证文件存在（删除前检查）
    fres = f_stat(file_path, &finfo);
    if (fres != FR_OK)
    {
        if (fres == FR_NO_FILE)
        {
            usb_printf("[DeleteFile] WARNING: File not found (path=%s)\r\n", file_path);
            ret = -3; // 文件不存在
        }
        else if (fres == FR_INVALID_NAME)
        {
            usb_printf("[DeleteFile] ERROR: Invalid path format (path=%s, code=%d)\r\n", file_path, fres);
            ret = -4; // 路径无效
        }
        else
        {
            usb_printf("[DeleteFile] ERROR: Stat failed (path=%s, code=%d)\r\n", file_path, fres);
            ret = -6;
        }
        goto send_reply;
    }

    // 防止删除目录
    if (finfo.fattrib & AM_DIR)
    {
        usb_printf("[DeleteFile] ERROR: Cannot delete directory (path=%s)\r\n", file_path);
        ret = -8;
        goto send_reply;
    }

    uint32_t file_size = finfo.fsize;
    usb_printf("[DeleteFile] File info: size=%u bytes\r\n", file_size);

    // 调用FATFS删除文件
    fres = f_unlink(file_path);

    if (fres == FR_OK)
    {
        // 验证删除结果（二次确认文件已不存在）
        memset(&finfo, 0, sizeof(finfo));
        FRESULT verify_res = f_stat(file_path, &finfo);

        if (verify_res == FR_NO_FILE)
        {
            uint64_t op_time_end = SoftTimeGetEpochNanosecond();
            usb_printf("[DeleteFile] SUCCESS: File deleted (path=%s, size=%u bytes, time=%llu ns)\r\n",
                       file_path, file_size, op_time_end - op_time_start);
            ret = RET_OK;
        }
        else
        {
            usb_printf("[DeleteFile] ERROR: Delete verification failed (path=%s, verify_code=%d)\r\n",
                       file_path, verify_res);
            ret = -9; // 删除验证失败
        }
    }
    else if (fres == FR_DENIED)
    {
        usb_printf("[DeleteFile] ERROR: Access denied (path=%s, code=%d)\r\n", file_path, fres);
        ret = -5; // 拒绝访问
    }
    else
    {
        usb_printf("[DeleteFile] ERROR: Operation failed (path=%s, code=%d)\r\n", file_path, fres);
        ret = -6; // 其他错误
    }

send_reply:
    // 构建回复包
    reply_frame_head = create_default_frame_head(0);
    memset(&reply_user_head, 0, sizeof(reply_user_head));
    reply_user_head.nIsValidFlag = 0x12345678;
    reply_user_head.nEventID = DVS_FILE_DELETE_OK;
    reply_user_head.nSourceType = SOURCE_TYPE_NO_DATA;
    reply_user_head.nDestinationID = DESTINATION_ARM_TO_PC;
    reply_user_head.nDataLength = 0;
    reply_user_head.nNanoSecond = SoftTimeGetEpochNanosecond();
    reply_user_head.nParameters0 = ret; // 删除结果：0=成功, <0=错误码

    delay_ms(100);

    pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
    return packet_len;
}

/* ==========================================================================
 * 文件下载（eMMC -> MCU -> PC）实现
 *
 * 协议流程（ACK握手模式，保证可靠传输）：
 *   PC  --[DVS_FILE_DOWNLOAD_START    + FileDownloadStartReq  ]--> MCU
 *   MCU --[DVS_FILE_DOWNLOAD_START_OK + FileDownloadStartReply]--> PC
 *   MCU --[DVS_FILE_DOWNLOAD_DATA     + FileDownloadDataPack  ]--> PC  (第0包)
 *   PC  --[DVS_FILE_DOWNLOAD_DATA_ACK + FileDownloadDataAck   ]--> MCU (确认第0包)
 *   MCU --[DVS_FILE_DOWNLOAD_DATA     + FileDownloadDataPack  ]--> PC  (第1包)
 *   ...
 *   PC  --[DVS_FILE_DOWNLOAD_STOP     + FileDownloadStopReq   ]--> MCU (全部收完后)
 *   MCU --[DVS_FILE_DOWNLOAD_STOP_OK  + FileDownloadStopReply ]--> PC
 * ========================================================================== */

#define DOWNLOAD_PACK_SIZE_DEFAULT (8192U) /* 8KB/包：帧开销 2.48%→1.25%，帧间隙摊薄×2。
                                            * g_download_buf/tx_buf 已按 MAX(8192) 分配零新增 RAM；
                                            * g_tx_packet(HyperRAM 堆 ~12.7KB) 容得下 8296B 帧；
                                            * PC 端全程按 packHead.packSize 泛化处理，无需改动。 */
#define DOWNLOAD_PACK_SIZE_MAX (8192U)     /* 最大每包字节数 */

/* 下载会话状态 */
typedef struct
{
    uint8_t active; /* 0=空闲, 1=窗口传输中, 2=全部已发出(末包无ACK)等STOP */
    uint32_t session_id;
    uint32_t total_size;
    uint32_t total_packs;
    uint32_t pack_size;       /* 实际每包大小 */
    uint32_t next_pack_index; /* 下一个要发送的包序号(0基) */
    uint32_t acked_index;     /* 已确认的最高包序号(0基); DOWNLOAD_ACK_NONE=尚无 */
    uint32_t bytes_sent;      /* 已发送字节数 */
    FIL fil;
    char file_path[256];
} FileDownloadSession;

static FileDownloadSession g_download_session = {0};

/* 读文件缓冲（静态，4字节对齐，避免 IDMA 问题） */
static uint8_t g_download_buf[DOWNLOAD_PACK_SIZE_MAX] __attribute__((aligned(4)));

/* CRC32 查找表（标准反射多项式 0xEDB88320，与逐位版/PC 端校验逐位一致）
 * 表驱动比逐位快约 8 倍（每字节 1 次查表 vs 8 次迭代）：逐位版 4KB ≈ 0.3-0.5ms，
 * HS 直连线时仅 ~1ms，循环工作藏不进在途传输会成为吞吐瓶颈。
 * const 表放 Flash（RO-data），零 RAM 占用——内部 RAM 区域已满载，.bss 加 1KB 即 L6406E。 */
static const uint32_t g_crc32_table[256] =
{
    0x00000000U, 0x77073096U, 0xEE0E612CU, 0x990951BAU, 0x076DC419U, 0x706AF48FU, 0xE963A535U, 0x9E6495A3U, 0x0EDB8832U, 0x79DCB8A4U, 0xE0D5E91EU, 0x97D2D988U, 0x09B64C2BU, 0x7EB17CBDU, 0xE7B82D07U, 0x90BF1D91U,
    0x1DB71064U, 0x6AB020F2U, 0xF3B97148U, 0x84BE41DEU, 0x1ADAD47DU, 0x6DDDE4EBU, 0xF4D4B551U, 0x83D385C7U, 0x136C9856U, 0x646BA8C0U, 0xFD62F97AU, 0x8A65C9ECU, 0x14015C4FU, 0x63066CD9U, 0xFA0F3D63U, 0x8D080DF5U,
    0x3B6E20C8U, 0x4C69105EU, 0xD56041E4U, 0xA2677172U, 0x3C03E4D1U, 0x4B04D447U, 0xD20D85FDU, 0xA50AB56BU, 0x35B5A8FAU, 0x42B2986CU, 0xDBBBC9D6U, 0xACBCF940U, 0x32D86CE3U, 0x45DF5C75U, 0xDCD60DCFU, 0xABD13D59U,
    0x26D930ACU, 0x51DE003AU, 0xC8D75180U, 0xBFD06116U, 0x21B4F4B5U, 0x56B3C423U, 0xCFBA9599U, 0xB8BDA50FU, 0x2802B89EU, 0x5F058808U, 0xC60CD9B2U, 0xB10BE924U, 0x2F6F7C87U, 0x58684C11U, 0xC1611DABU, 0xB6662D3DU,
    0x76DC4190U, 0x01DB7106U, 0x98D220BCU, 0xEFD5102AU, 0x71B18589U, 0x06B6B51FU, 0x9FBFE4A5U, 0xE8B8D433U, 0x7807C9A2U, 0x0F00F934U, 0x9609A88EU, 0xE10E9818U, 0x7F6A0DBBU, 0x086D3D2DU, 0x91646C97U, 0xE6635C01U,
    0x6B6B51F4U, 0x1C6C6162U, 0x856530D8U, 0xF262004EU, 0x6C0695EDU, 0x1B01A57BU, 0x8208F4C1U, 0xF50FC457U, 0x65B0D9C6U, 0x12B7E950U, 0x8BBEB8EAU, 0xFCB9887CU, 0x62DD1DDFU, 0x15DA2D49U, 0x8CD37CF3U, 0xFBD44C65U,
    0x4DB26158U, 0x3AB551CEU, 0xA3BC0074U, 0xD4BB30E2U, 0x4ADFA541U, 0x3DD895D7U, 0xA4D1C46DU, 0xD3D6F4FBU, 0x4369E96AU, 0x346ED9FCU, 0xAD678846U, 0xDA60B8D0U, 0x44042D73U, 0x33031DE5U, 0xAA0A4C5FU, 0xDD0D7CC9U,
    0x5005713CU, 0x270241AAU, 0xBE0B1010U, 0xC90C2086U, 0x5768B525U, 0x206F85B3U, 0xB966D409U, 0xCE61E49FU, 0x5EDEF90EU, 0x29D9C998U, 0xB0D09822U, 0xC7D7A8B4U, 0x59B33D17U, 0x2EB40D81U, 0xB7BD5C3BU, 0xC0BA6CADU,
    0xEDB88320U, 0x9ABFB3B6U, 0x03B6E20CU, 0x74B1D29AU, 0xEAD54739U, 0x9DD277AFU, 0x04DB2615U, 0x73DC1683U, 0xE3630B12U, 0x94643B84U, 0x0D6D6A3EU, 0x7A6A5AA8U, 0xE40ECF0BU, 0x9309FF9DU, 0x0A00AE27U, 0x7D079EB1U,
    0xF00F9344U, 0x8708A3D2U, 0x1E01F268U, 0x6906C2FEU, 0xF762575DU, 0x806567CBU, 0x196C3671U, 0x6E6B06E7U, 0xFED41B76U, 0x89D32BE0U, 0x10DA7A5AU, 0x67DD4ACCU, 0xF9B9DF6FU, 0x8EBEEFF9U, 0x17B7BE43U, 0x60B08ED5U,
    0xD6D6A3E8U, 0xA1D1937EU, 0x38D8C2C4U, 0x4FDFF252U, 0xD1BB67F1U, 0xA6BC5767U, 0x3FB506DDU, 0x48B2364BU, 0xD80D2BDAU, 0xAF0A1B4CU, 0x36034AF6U, 0x41047A60U, 0xDF60EFC3U, 0xA867DF55U, 0x316E8EEFU, 0x4669BE79U,
    0xCB61B38CU, 0xBC66831AU, 0x256FD2A0U, 0x5268E236U, 0xCC0C7795U, 0xBB0B4703U, 0x220216B9U, 0x5505262FU, 0xC5BA3BBEU, 0xB2BD0B28U, 0x2BB45A92U, 0x5CB36A04U, 0xC2D7FFA7U, 0xB5D0CF31U, 0x2CD99E8BU, 0x5BDEAE1DU,
    0x9B64C2B0U, 0xEC63F226U, 0x756AA39CU, 0x026D930AU, 0x9C0906A9U, 0xEB0E363FU, 0x72076785U, 0x05005713U, 0x95BF4A82U, 0xE2B87A14U, 0x7BB12BAEU, 0x0CB61B38U, 0x92D28E9BU, 0xE5D5BE0DU, 0x7CDCEFB7U, 0x0BDBDF21U,
    0x86D3D2D4U, 0xF1D4E242U, 0x68DDB3F8U, 0x1FDA836EU, 0x81BE16CDU, 0xF6B9265BU, 0x6FB077E1U, 0x18B74777U, 0x88085AE6U, 0xFF0F6A70U, 0x66063BCAU, 0x11010B5CU, 0x8F659EFFU, 0xF862AE69U, 0x616BFFD3U, 0x166CCF45U,
    0xA00AE278U, 0xD70DD2EEU, 0x4E048354U, 0x3903B3C2U, 0xA7672661U, 0xD06016F7U, 0x4969474DU, 0x3E6E77DBU, 0xAED16A4AU, 0xD9D65ADCU, 0x40DF0B66U, 0x37D83BF0U, 0xA9BCAE53U, 0xDEBB9EC5U, 0x47B2CF7FU, 0x30B5FFE9U,
    0xBDBDF21CU, 0xCABAC28AU, 0x53B39330U, 0x24B4A3A6U, 0xBAD03605U, 0xCDD70693U, 0x54DE5729U, 0x23D967BFU, 0xB3667A2EU, 0xC4614AB8U, 0x5D681B02U, 0x2A6F2B94U, 0xB40BBE37U, 0xC30C8EA1U, 0x5A05DF1BU, 0x2D02EF8DU
};

static uint32_t download_crc32(const uint8_t *buf, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFF;
    for (uint32_t i = 0; i < len; i++)
        crc = g_crc32_table[(crc ^ buf[i]) & 0xFFU] ^ (crc >> 8);
    return ~crc;
}

/* 发送带数据的帧 */
static uint32_t download_send_with_data(uint32_t event_id,
                                        const void *payload,
                                        uint32_t payload_len)
{
    FrameHeadInfo frame_head = create_default_frame_head(0);
    UserDataHeadInfo user_head = create_user_data_head(
        event_id,
        SOURCE_TYPE_WITH_DATAS,
        DESTINATION_ARM_TO_PC,
        payload_len);
    uint32_t packet_len = 0;
    pack_data((const uint8_t *)payload, payload_len,
              &user_head, &frame_head, &packet_len);
    return packet_len;
}

/* 发送缓冲：文件作用域，首发与 ACK 超时重发共用（不新增 RAM 占用） */
static uint8_t tx_buf[sizeof(SendRecordPackHead) + DOWNLOAD_PACK_SIZE_MAX]
    __attribute__((aligned(4)));

/* --------------------------------------------------------------------------
 * 滑动窗口发送：连发 W 包再等 ACK，吞吐 = W×包/RTT，受 FS 线速(~1MB/s)封顶。
 * W=6 时 RTT≈57ms 即被窗口限死在 ~430KB/s；加大到 24 把窗口受限吞吐推到线速上限。
 * - 帧格式/包大小不变；ACK 取自 UserDataHeadInfo.nParameters1(packIndex,1基)/nParameters0(result)；
 * - PC 对末包不回 ACK(直接 STOP)，故全部发出后转 active=2 等 STOP；
 * - 1.5s 无 ACK 进展 → 重发窗口内全部未确认包；PC 按 currentPackAddr 写入，重复包幂等；
 * - burst 期间的 ACK 由 ESP32 侧 SPSC 接收队列缓存(不丢)，窗口得以正常滑动。
 * -------------------------------------------------------------------------- */
#define DOWNLOAD_WINDOW_PACKS   (24U)
#define DOWNLOAD_ACK_TIMEOUT_MS (1500U)
#define DOWNLOAD_ACK_NONE       (0xFFFFFFFFU)
/* 重发上限：PC 取消下载后不再回 ACK/STOP，MCU 在数轮重发后自动中止会话，
 * 避免对已无活跃会话的 PC 无限持续发送 DVS_FILE_DOWNLOAD_DATA。 */
#define DOWNLOAD_MAX_RETRY_ROUNDS (5U)      /* ACK 停滞重发轮数上限（重发5次后仍无进展即中止，约9s） */
#define DOWNLOAD_MAX_STOP_RESEND  (3U)      /* active=2 阶段末包重发上限（重发3次后仍无 STOP 即中止，约12s） */

static uint32_t g_download_last_progress_tick;
static UINT g_download_prefetch_bytes;      /* eMMC 预读：把读延迟与在途传输重叠 */
static uint32_t g_download_prefetch_index;
static bool g_download_prefetch_valid;
static uint32_t g_download_retry_rounds;    /* 连续无 ACK 进展的重发轮数（收到新 ACK 即清零） */
static uint32_t g_download_stop_resends;    /* active=2 阶段末包重发次数（收到 STOP 即清零） */
/* 旧停等 PC 兼容：其 ACK 构造器丢弃包号参数（nParameters1 恒 0，无包身份信息）。
 * 首个值 0 的 ACK 锁存 legacy 模式：窗口降为 1（在途单包时"任一 ACK=上一包已确认"
 * 无歧义）、幂等推进（acked=next-1，重复 ACK 无害）、快速超时抵消旧 PC 高 ACK 丢包。
 * 数据通道本身可靠（USB 链路 CRC / TCP），故"已发必达"成立，丢 ACK 只拖慢不丢数据。
 * 新 PC 的 ACK 恒为 1..total，值 0 不可能出现——无误判风险。会话开始/结束复位。 */
static bool g_download_legacy = false;
#define DOWNLOAD_LEGACY_ACK_TIMEOUT_MS (300U) /* legacy: ACK 超时缩短，快速从丢 ACK 恢复 */
#define DOWNLOAD_LEGACY_MAX_ROUNDS    (50U)   /* legacy: 重发上限放宽，死链路 ~15s 仍中止 */

/* 会话自中止：PC 取消/掉线导致长时间无 ACK 进展时，MCU 主动关闭会话并停止发送。
 * 正常路径仍由 PC 发 DVS_FILE_DOWNLOAD_STOP 结束会话，这里是兜底。 */
static void download_session_abort(const char *reason)
{
    if (g_download_session.active)
    {
        f_close(&g_download_session.fil);
        usb_printf("[Download] Session aborted (%s): sent=%lu/%u bytes, packs=%lu\r\n",
                   reason,
                   (unsigned long)g_download_session.bytes_sent,
                   (unsigned int)g_download_session.total_size,
                   (unsigned long)g_download_session.total_packs);
    }
    memset(&g_download_session, 0, sizeof(g_download_session));
    g_download_retry_rounds = 0;
    g_download_stop_resends = 0;
    g_download_prefetch_valid = false;
    g_download_legacy = false;
}

/* 组包并发送第 index0 包(0基) */
static void download_tx_pack(uint32_t index0, const uint8_t *data, UINT len)
{
    SendRecordPackHead pack_head;
    pack_head.totalPackNum = g_download_session.total_packs;
    pack_head.currentPackIdx = index0 + 1U;                 /* 从1开始计数 */
    pack_head.currentPackAddr = index0 * g_download_session.pack_size;
    pack_head.packSize = len;
    pack_head.crc32 = download_crc32(data, len);
    pack_head.reserved = 0;

    memcpy(tx_buf, &pack_head, sizeof(SendRecordPackHead));
    memcpy(tx_buf + sizeof(SendRecordPackHead), data, len);
    (void)download_send_with_data(DVS_FILE_DOWNLOAD_DATA, tx_buf,
                                  sizeof(SendRecordPackHead) + len);
    g_download_last_progress_tick = HAL_GetTick();
}

/* 预读下一包到 g_download_buf */
static void download_prefetch_next(void)
{
    if (g_download_prefetch_valid || (g_download_session.active == 0U) ||
        (g_download_session.next_pack_index >= g_download_session.total_packs))
    {
        return;
    }
    if (f_lseek(&g_download_session.fil,
                (FSIZE_t)g_download_session.next_pack_index *
                    g_download_session.pack_size) != FR_OK)
    {
        return;
    }
    UINT br = 0;
    if (f_read(&g_download_session.fil, g_download_buf,
               g_download_session.pack_size, &br) != FR_OK)
    {
        return;
    }
    g_download_prefetch_index = g_download_session.next_pack_index;
    g_download_prefetch_bytes = br;
    g_download_prefetch_valid = true;
}

/* ACK 停滞重发：1.5s 无进展则重发窗口内全部未确认包；末包发出后 3s 无 STOP 重发末包。
 * 重发有上限：超过上限说明 PC 侧已无活跃会话（取消下载/掉线），自中止会话停止发送。 */
static void USB_DownloadPoll(void)
{
    const uint32_t ack_timeout_ms = g_download_legacy ? DOWNLOAD_LEGACY_ACK_TIMEOUT_MS
                                                      : DOWNLOAD_ACK_TIMEOUT_MS;
    const uint32_t max_rounds = g_download_legacy ? DOWNLOAD_LEGACY_MAX_ROUNDS
                                                  : DOWNLOAD_MAX_RETRY_ROUNDS;
    if ((g_download_session.active == 1U) &&
        (g_download_session.next_pack_index >
         (g_download_session.acked_index + 1U)) &&
        ((HAL_GetTick() - g_download_last_progress_tick) > ack_timeout_ms))
    {
        if (++g_download_retry_rounds > max_rounds)
        {
            download_session_abort("ACK timeout, no progress");
            return;
        }

        const uint32_t first_unacked = g_download_session.acked_index + 1U;
        usb_printf("[Download] ACK timeout, resend packs %lu..%lu (round %lu/%lu)\r\n",
                   (unsigned long)(first_unacked + 1U),
                   (unsigned long)g_download_session.next_pack_index,
                   (unsigned long)g_download_retry_rounds,
                   (unsigned long)max_rounds);

        g_download_prefetch_valid = false; /* g_download_buf 将被重读覆盖 */
        for (uint32_t i = first_unacked; i < g_download_session.next_pack_index; ++i)
        {
            /* 每 4 包向 RX 队列让路：弱信号下单包可达 400ms 超时，24 包爆发会独占
             * 主循环 ~10s，STOP/ACK 在队列干等（取消无响应、STOP_OK/重试 START 迟到）。
             * 让路后若 STOP 已处理(active=0)，立即中止爆发。 */
            if ((i & 3U) == 0U)
            {
                app_service_rx_frames();
                if (!g_download_session.active)
                    break;
            }
            if (f_lseek(&g_download_session.fil,
                        (FSIZE_t)i * g_download_session.pack_size) != FR_OK)
            {
                break;
            }
            UINT br = 0;
            if (f_read(&g_download_session.fil, g_download_buf,
                       g_download_session.pack_size, &br) != FR_OK)
            {
                break;
            }
            if (br == 0U)
            {
                break;
            }
            download_tx_pack(i, g_download_buf, br);
        }
        g_download_last_progress_tick = HAL_GetTick();
    }

    /* 末包无 ACK（PC 收完直接发 STOP）：全部发出后 3s 未收到 STOP，重发末包；
     * 重发超过上限仍无 STOP，视为 PC 已取消/掉线，自中止会话 */
    if ((g_download_session.active == 2U) &&
        (g_download_session.total_packs != 0U) &&
        ((HAL_GetTick() - g_download_last_progress_tick) > 3000U))
    {
        if (++g_download_stop_resends > DOWNLOAD_MAX_STOP_RESEND)
        {
            download_session_abort("STOP timeout");
            return;
        }

        const uint32_t last_index = g_download_session.total_packs - 1U;
        usb_printf("[Download] STOP timeout, resend last pack %lu (%lu/%lu)\r\n",
                   (unsigned long)g_download_session.total_packs,
                   (unsigned long)g_download_stop_resends,
                   (unsigned long)DOWNLOAD_MAX_STOP_RESEND);
        if (f_lseek(&g_download_session.fil,
                    (FSIZE_t)last_index * g_download_session.pack_size) == FR_OK)
        {
            UINT br = 0;
            if ((f_read(&g_download_session.fil, g_download_buf,
                        g_download_session.pack_size, &br) == FR_OK) && (br != 0U))
            {
                download_tx_pack(last_index, g_download_buf, br);
            }
        }
    }
}

/* 窗口泵：窗口有空位且还有未发包就继续发 */
static void download_window_pump(void)
{
    while ((g_download_session.active == 1U) &&
           (g_download_session.next_pack_index < g_download_session.total_packs) &&
           ((g_download_session.next_pack_index -
             (g_download_session.acked_index + 1U)) <
            (g_download_legacy ? 1U : DOWNLOAD_WINDOW_PACKS)))
    {
        const uint32_t index0 = g_download_session.next_pack_index;
        UINT br = 0;

        if (g_download_prefetch_valid && (g_download_prefetch_index == index0))
        {
            /* 命中预读（数据已在 g_download_buf） */
            br = g_download_prefetch_bytes;
            g_download_prefetch_valid = false;
        }
        else
        {
            if (f_lseek(&g_download_session.fil,
                        (FSIZE_t)index0 * g_download_session.pack_size) != FR_OK)
            {
                usb_printf("[Download] f_lseek failed: pack=%lu\r\n",
                           (unsigned long)index0);
                f_close(&g_download_session.fil);
                memset(&g_download_session, 0, sizeof(g_download_session));
                return;
            }
            if (f_read(&g_download_session.fil, g_download_buf,
                       g_download_session.pack_size, &br) != FR_OK)
            {
                usb_printf("[Download] f_read failed: pack=%lu\r\n",
                           (unsigned long)index0);
                f_close(&g_download_session.fil);
                memset(&g_download_session, 0, sizeof(g_download_session));
                return;
            }
        }

        if (br == 0U)
        {
            /* 索引越过文件尾：按全部发出处理 */
            g_download_session.next_pack_index = g_download_session.total_packs;
            break;
        }

        download_tx_pack(index0, g_download_buf, br);
        g_download_session.next_pack_index = index0 + 1U;
        g_download_session.bytes_sent += br;

        /* 限频日志：每 64 包一条(每条日志也是一次 CDC TX,逐包打印会挤占发送窗口) */
        if (((index0 % 64U) == 0U) ||
            (g_download_session.next_pack_index >= g_download_session.total_packs))
        {
            usb_printf("[Download] Pack %lu/%lu sent, bytes=%u, total_sent=%lu\r\n",
                       (unsigned long)(index0 + 1U),
                       (unsigned long)g_download_session.total_packs,
                       (unsigned int)br,
                       (unsigned long)g_download_session.bytes_sent);
        }

        /* 预读下一包（数据与在途传输重叠） */
        download_prefetch_next();

        if (g_download_session.next_pack_index >= g_download_session.total_packs)
        {
            /* 全部发出（末包无 ACK，等 PC 的 STOP） */
            g_download_session.active = 2U;
            usb_printf("[Download] All packs sent, waiting for STOP\r\n");
        }
    }
}

/* --------------------------------------------------------------------------
 * DVS_FILE_DOWNLOAD_START 处理：PC 发起下载请求（接收文件名字符串）
 * -------------------------------------------------------------------------- */
static uint32_t USB_DownloadFileStart(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)frame_head;

    FrameHeadInfo reply_frame_head = create_default_frame_head(0);
    UserDataHeadInfo reply_user_head = {0};

    uint32_t packet_len = 0;

    int32_t ret = 0;
    char file_path[256] = {0};

    if (g_download_session.active)
    {
        usb_printf("[Download] Session already active\r\n");
        ret = -1;
        goto send_start_reply;
    }

    /* 验证输入 */
    if (data_in == NULL || data_len == 0 || data_len > 255)
    {
        usb_printf("[Download] START payload invalid (len=%u)\r\n", data_len);
        ret = -2;
        goto send_start_reply;
    }

    /* 文件名字符串处理 */
    memcpy(file_path, data_in, data_len);
    file_path[data_len] = '\0';

    /* 打开文件 */
    FRESULT fres = f_open(&g_download_session.fil,
                          file_path,
                          FA_OPEN_EXISTING | FA_READ);
    if (fres != FR_OK)
    {
        usb_printf("[Download] f_open failed: path=%s res=%d\r\n",
                   file_path, fres);
        ret = -3;
        goto send_start_reply;
    }

    uint32_t file_size = f_size(&g_download_session.fil);
    uint32_t pack_size = DOWNLOAD_PACK_SIZE_DEFAULT; /* 使用默认包大小 */
    uint32_t total_packs = (file_size + pack_size - 1) / pack_size;
    if (total_packs == 0)
        total_packs = 1;

    /* 断点续传：START.nParameters0 = 续传包号(0基；0/缺省=全新下载，兼容老 PC)。
     * 续传点 >= 总包数(文件被覆盖/缩小) → 返回 -4，PC 删记录后回退全新下载。 */
    const uint32_t resume_pack = (uint32_t)user_head->nParameters0;
    uint32_t resume_from = 0;
    if (resume_pack > 0U)
    {
        if (resume_pack >= total_packs)
        {
            usb_printf("[Download] resume pack %lu invalid (total=%lu)\r\n",
                       (unsigned long)resume_pack, (unsigned long)total_packs);
            f_close(&g_download_session.fil);
            ret = -4;
            goto send_start_reply;
        }
        resume_from = resume_pack;
    }

    /* 初始化会话 */
    g_download_legacy = false; /* 新会话复位 legacy 锁存（首个值 0 ACK 再检测） */
    g_download_session.active = 1;
    g_download_session.session_id = HAL_GetTick();
    g_download_session.total_size = file_size;
    g_download_session.total_packs = total_packs;
    g_download_session.pack_size = pack_size;
    g_download_session.next_pack_index = resume_from;
    g_download_session.acked_index =
        (resume_from == 0U) ? DOWNLOAD_ACK_NONE : (resume_from - 1U);
    g_download_session.bytes_sent = resume_from * pack_size;
    strncpy(g_download_session.file_path, file_path,
            sizeof(g_download_session.file_path) - 1);

    usb_printf("[Download] Session started: path=%s size=%lu packs=%lu resume_from=%lu\r\n",
               g_download_session.file_path,
               file_size, total_packs, (unsigned long)resume_from);

    ret = 0; /* 成功 */

    /* 回复 START_OK，通过 nParameters0 报告结果 */
    reply_user_head.nIsValidFlag = 0x12345678;
    reply_user_head.nEventID = DVS_FILE_DOWNLOAD_START_OK;
    reply_user_head.nSourceType = SOURCE_TYPE_NO_DATA;
    reply_user_head.nDestinationID = DESTINATION_ARM_TO_PC;
    reply_user_head.nDataLength = 0;
    reply_user_head.nNanoSecond = SoftTimeGetEpochNanosecond();
    reply_user_head.nParameters0 = ret; /* 0=成功, 负数=错误码 */
    /* 续传校验回显：PC 与本地记录比对（文件大小+包大小），不一致则放弃续传转全新 */
    reply_user_head.nParameters1 = (int32_t)file_size;
    reply_user_head.nParameters2 = (int32_t)pack_size;

    pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);

    /* 窗口化发送前几包（W=DOWNLOAD_WINDOW_PACKS） */
    g_download_last_progress_tick = HAL_GetTick();
    g_download_prefetch_valid = false;
    g_download_retry_rounds = 0;
    g_download_stop_resends = 0;
    download_window_pump();

    return packet_len;

send_start_reply:;
    /* 回复 START_OK，通过 nParameters0 报告结果 */

    reply_user_head.nIsValidFlag = 0x12345678;
    reply_user_head.nEventID = DVS_FILE_DOWNLOAD_START_OK;
    reply_user_head.nSourceType = SOURCE_TYPE_NO_DATA;
    reply_user_head.nDestinationID = DESTINATION_ARM_TO_PC;
    reply_user_head.nDataLength = 0;
    reply_user_head.nNanoSecond = SoftTimeGetEpochNanosecond();
    reply_user_head.nParameters0 = ret; /* 0=成功, 负数=错误码 */

    pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);

    return packet_len;
}

/* --------------------------------------------------------------------------
 * DVS_FILE_DOWNLOAD_DATA_ACK 处理：PC 确认收到一包，MCU 发下一包
 * 数据格式：pack_index (4字节，从1开始），result (4字节，0=OK)
 * -------------------------------------------------------------------------- */
static uint32_t USB_DownloadFileDataAck(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)data_in;
    (void)data_len;
    (void)frame_head;

    if (!g_download_session.active)
    {
        usb_printf("[Download] ACK received but no active session\r\n");
        return 0;
    }

    /* PC 的 ACK（getSendDataWithNoDatas）：
     * nParameters1 = packIndex(1基), nParameters0 = result(0=OK, <0=请求重传) */
    const uint32_t pack_index_1base = (uint32_t)user_head->nParameters1;
    const int32_t result = user_head->nParameters0;

    if (pack_index_1base == 0U)
    {
        /* 旧停等 PC：ACK 无包身份（构造器丢弃参数，nParameters1 恒 0）。
         * 锁存 legacy 模式并按"最后已发那包已确认"幂等推进——数据链路可靠，
         * 重复 ACK 无害、丢失由 300ms 快速重发兜底。 */
        if (!g_download_legacy)
        {
            g_download_legacy = true;
            usb_printf("[Download] legacy PC detected (ACK index 0) -> stop-and-wait mode\r\n");
        }
        if (g_download_session.next_pack_index > 0U)
        {
            g_download_session.acked_index = g_download_session.next_pack_index - 1U;
            g_download_last_progress_tick = HAL_GetTick();
            g_download_retry_rounds = 0;
        }
        download_window_pump();
        return 0;
    }
    if (pack_index_1base > g_download_session.total_packs)
    {
        usb_printf("[Download] ACK index out of range: %lu\r\n",
                   (unsigned long)pack_index_1base);
        return 0;
    }
    const uint32_t index0 = pack_index_1base - 1U;

    if (result != 0)
    {
        /* PC 请求重传：窗口回退到该包重发 */
        usb_printf("[Download] PC requested retransmit pack %lu (result=%ld)\r\n",
                   (unsigned long)pack_index_1base, (long)result);
        g_download_session.next_pack_index = index0;
        g_download_session.acked_index =
            (index0 == 0U) ? DOWNLOAD_ACK_NONE : (index0 - 1U);
        g_download_session.bytes_sent = index0 * g_download_session.pack_size;
        g_download_prefetch_valid = false;
        g_download_session.active = 1U;
        g_download_last_progress_tick = HAL_GetTick();
        g_download_retry_rounds = 0; /* 有 ACK 往来即视为有进展，清零重发计数 */
        download_window_pump();
        return 0;
    }

    /* 重复/过期 ACK 忽略；新 ACK 推进窗口。
     * 注意：acked_index 初值为 DOWNLOAD_ACK_NONE(0xFFFFFFFF)。首个 ACK(pack1,
     * index0=0)若不特判，`0 > 0xFFFFFFFF` 在无符号比较下恒为假 → acked 永不推进
     * → 窗口卡在首窗 6 包、ACK 超时重发死循环。故哨兵值必须特判放行。 */
    if ((g_download_session.acked_index == DOWNLOAD_ACK_NONE) ||
        (index0 > g_download_session.acked_index))
    {
        g_download_session.acked_index = index0;
        g_download_last_progress_tick = HAL_GetTick();
        g_download_retry_rounds = 0; /* 窗口有推进，清零重发计数 */
    }

    download_window_pump();
    return 0;
}

/* --------------------------------------------------------------------------
 * DVS_FILE_DOWNLOAD_STOP 处理：PC 通知结束（正常完成或取消）
 * 数据格式：abort_flag (1字节，0=正常完成, 1=中止)
 * -------------------------------------------------------------------------- */
static uint32_t USB_DownloadFileStop(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)data_in;
    (void)data_len;
    (void)frame_head;

    int32_t ret = 0;

    /* 到达即记录（含无会话情形）：完成握手丢帧排查用 */
    usb_printf("[Download] STOP received (active=%u)\r\n",
               (unsigned)g_download_session.active);
    g_download_legacy = false; /* 会话结束，复位 legacy 锁存 */
    if (g_download_session.active)
    {
        f_close(&g_download_session.fil);
        usb_printf("[Download] Session closed: sent=%lu bytes\r\n",
                   g_download_session.bytes_sent);
        memset(&g_download_session, 0, sizeof(g_download_session));
        g_download_retry_rounds = 0;
        g_download_stop_resends = 0;
        g_download_prefetch_valid = false;
        ret = 0; /* 成功 */
    }
    else
    {
        /* 没有活跃会话，仍返回成功 */
        ret = 0;
    }

    /* 回复 STOP_OK，通过 nParameters0 报告结果 */
    FrameHeadInfo reply_frame_head = create_default_frame_head(0);
    UserDataHeadInfo reply_user_head = {0};
    reply_user_head.nIsValidFlag = 0x12345678;
    reply_user_head.nEventID = DVS_FILE_DOWNLOAD_STOP_OK;
    reply_user_head.nSourceType = SOURCE_TYPE_NO_DATA;
    reply_user_head.nDestinationID = DESTINATION_ARM_TO_PC;
    reply_user_head.nDataLength = 0;
    reply_user_head.nNanoSecond = SoftTimeGetEpochNanosecond();
    reply_user_head.nParameters0 = ret; /* 0=成功, 负数=错误码 */

    uint32_t packet_len = 0;
    pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
    return packet_len;
}

uint64_t heart_recv_time = 0;
// 处理PC->ARM的事件
void on_frame(uint8_t *data, uint32_t len)
{

    // // 解包
    // uint8_t *unpacked_data = NULL;
    // UserDataHeadInfo unpacked_head;
    // FrameHeadInfo unpacked_frame_head;
    // uint32_t unpacked_data_len = 0;

    // int result = unpack_data(frame, frame_len, &unpacked_data,
    //                          &unpacked_head, &unpacked_frame_head,
    //                          &unpacked_data_len);

    uint8_t *ptr = data;

    // ----------------FrameHeadInfo------------------

    FrameHeadInfo *frameHeadInfo = (FrameHeadInfo *)ptr;

    ptr += sizeof(FrameHeadInfo);

    // ----------------FrameLen------------------

    uint32_t *frameLen = (uint32_t *)ptr;

    ptr += sizeof(uint32_t);

    // ----------------UserDataHeadInfo------------------

    UserDataHeadInfo *userDataHeadInfo = (UserDataHeadInfo *)ptr;

    ptr += sizeof(UserDataHeadInfo);

    // -----------------Data------------------

    uint8_t *userData = ptr;

    // -----------------------------------

    // usb_printf("---------------------on_frame: %d %d \n", len, userDataHeadInfo->nDataLength);

    heart_recv_time = dwt_get_us();
    bool frame_matched = false;
    for (uint8_t i = 0; i < sizeof(protocol_getdata) / sizeof(protocol_getdata[0]); i++)
    {
        if (userDataHeadInfo->nEventID == protocol_getdata[i].usb_frame_tag)
        {
            frame_matched = true;
            protocol_getdata[i].usb_process_handle(userData, userDataHeadInfo->nDataLength, frameHeadInfo, userDataHeadInfo);
        }
    }

    /* 透传排障日志：未匹配任何 handler 的事件号。
     * 若 PC 把 RUN(0x20001) 误改写为 V0 事件号(0x2001)等，会在这里现形
     * （表现为"指令发了但设备无反应"）。PC 心跳 0x100B 无 handler，属正常噪音。 */
    if (!frame_matched)
    {
        usb_printf("[on_frame] unhandled eventID=0x%08lX len=%d dest=%d\r\n",
                   (unsigned long)userDataHeadInfo->nEventID,
                   (int)userDataHeadInfo->nDataLength,
                   (int)userDataHeadInfo->nDestinationID);
    }
}

// 处理ARM->PC的事件
void IdaProcessor(void)
{
    static uint64_t time_l;
    static uint64_t heart_time_l;
    uint64_t time_n = 0;
    int32_t time_off = 0;
    uint32_t time_out = 0;

    /* Runtime ESP32 network provisioning is independent of the normal
     * detect/heartbeat schedule. */
    USB_LinkConfig_Process();

    /* 下载 ACK 停滞重传（桥上偶发丢帧的自恢复） */
    USB_DownloadPoll();

    time_out = (g_IdaSystemStatus.st_dev_link.link_status == USB_CONNECTED) ? TIMEOUT_20000 : TIMEOUT_5000;
    time_n = dwt_get_us();
    time_off = (time_n - time_l) / 1000;
    if (time_off > time_out)
    {
        memcpy(&time_l, &time_n, sizeof(uint64_t));
        uint32_t data_len = 0;
        data_len = USB_DetectPeriod();
        if (data_len == 0)
        {
            // printf("USB_DetectPeriod err.\n");
        }
    }
    if (g_IdaSystemStatus.st_dev_link.link_status == USB_CONNECTED)
    {
        time_off = (time_n - heart_time_l) / 1000;
        if (time_off > TIMEOUT_5000)
        {
            memcpy(&heart_time_l, &time_n, sizeof(uint64_t));
            PackReplyWithoutDatas(DVS_INIT_CONNECT_DETECT_OK);
        }
    }
    // if ((g_IdaSystemStatus.st_dev_link.link_status != USB_IDLE) &&
    //     (g_IdaSystemStatus.st_dev_link.link_status != USB_DISCONNECTED))
    // {
    //     time_off = (time_n - heart_recv_time) / 1000;
    //     if (time_off >= TIMEOUT_30000)
    //     {
    //         // disconnect

    //         SystemStatusInit();
    //         AdcCollectorContrl(g_IdaSystemStatus.st_dev_run.run_flag);
    //         AdcCbClear();
    //     }
    // }
    if (g_IdaSystemStatus.st_dev_mode.reset_all_flag == 1)
    {
        time_off = (time_n - g_reset_time) / 1000;
        if (time_off > TIMEOUT_1000)
        {
            g_reset_time = 0;
            g_IdaSystemStatus.st_dev_mode.reset_all_flag = 0;
            NVIC_SystemReset();
        }
    }
}

FRESULT clear_file_content(const char *path)
{
    FRESULT res;
    res = f_unlink(path);
    res = ((res == FR_NO_FILE) || (res == FR_OK)) ? FR_OK : res;
    return res;
}

// 处理PC->ARM的DVS_INIT_ZEROING事件（留待后续模块添加）
static uint32_t USB_Zeroing_Reply(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)data_in;
    (void)data_len;
    (void)frame_head;

    int32_t result = 0;
    int32_t channel = user_head->nParameters0;

    FrameHeadInfo reply_frame_head = create_default_frame_head(0);
    UserDataHeadInfo reply_user_head = create_user_data_head(DVS_INIT_ZEROING_OK,
                                                             SOURCE_TYPE_NO_DATA,
                                                             DESTINATION_ARM_TO_PC,
                                                             0);
    reply_user_head.nParameters0 = result;
    reply_user_head.nParameters1 = channel;

    uint32_t packet_len = 0;
    pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
    return packet_len;
}

// 处理PC->ARM的DVS_FILE_CALIBRATION_READ事件
static uint32_t USB_CalibrationRead(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)data_in;
    (void)data_len;
    (void)frame_head;
    (void)user_head;

    FIL fil;
    FRESULT fres;
    uint8_t *calib_data = NULL;
    uint32_t file_size = 0;
    UINT br;
    int32_t ret = RET_OK;

    usb_printf("[CalibrationRead] Reading calibration file: %s\r\n", CALIBRATION_FILE_PATH);

    // 打开校准文件
    fres = f_open(&fil, CALIBRATION_FILE_PATH, FA_READ);
    if (fres != FR_OK)
    {
        if (fres == FR_NO_FILE)
        {
            usb_printf("[CalibrationRead] Calibration file not found\r\n");
        }
        else
        {
            usb_printf("[CalibrationRead] f_open failed: %d\r\n", fres);
        }
        ret = -1;
        goto send_reply;
    }

    // 获取文件大小
    file_size = f_size(&fil);
    if (file_size == 0)
    {
        usb_printf("[CalibrationRead] Calibration file is empty\r\n");
        f_close(&fil);
        ret = -2;
        goto send_reply;
    }

    // 限制最大文件大小（防止内存溢出）
    if (file_size > 64 * 1024) // 最大64KB
    {
        usb_printf("[CalibrationRead] File too large: %u bytes\r\n", file_size);
        f_close(&fil);
        ret = -3;
        goto send_reply;
    }

    // 分配内存
    calib_data = (uint8_t *)mymalloc(SRAMEX, file_size);
    if (calib_data == NULL)
    {
        usb_printf("[CalibrationRead] Memory allocation failed\r\n");
        f_close(&fil);
        ret = -4;
        goto send_reply;
    }

    // 读取文件内容
    fres = f_read(&fil, calib_data, file_size, &br);
    f_close(&fil);

    if (fres != FR_OK || br != file_size)
    {
        usb_printf("[CalibrationRead] f_read failed: res=%d br=%u expected=%u\r\n", fres, br, file_size);
        myfree(SRAMEX, calib_data);
        ret = -5;
        goto send_reply;
    }

    usb_printf("[CalibrationRead] Success: read %u bytes\r\n", file_size);

    // 发送数据
    {
        FrameHeadInfo reply_frame_head = create_default_frame_head(0);
        UserDataHeadInfo reply_user_head = create_user_data_head(
            DVS_FILE_CALIBRATION_READ_OK,
            SOURCE_TYPE_WITH_DATAS,
            DESTINATION_ARM_TO_PC,
            file_size);
        reply_user_head.nParameters0 = RET_OK;

        uint32_t packet_len = 0;
        pack_data(calib_data, file_size, &reply_user_head, &reply_frame_head, &packet_len);

        myfree(SRAMEX, calib_data);
        return packet_len;
    }

send_reply:
    // 发送错误回复
    {
        FrameHeadInfo reply_frame_head = create_default_frame_head(0);
        UserDataHeadInfo reply_user_head = {0};
        reply_user_head.nIsValidFlag = 0x12345678;
        reply_user_head.nEventID = DVS_FILE_CALIBRATION_READ_OK;
        reply_user_head.nSourceType = SOURCE_TYPE_NO_DATA;
        reply_user_head.nDestinationID = DESTINATION_ARM_TO_PC;
        reply_user_head.nDataLength = 0;
        reply_user_head.nNanoSecond = SoftTimeGetEpochNanosecond();
        reply_user_head.nParameters0 = ret;

        uint32_t packet_len = 0;
        pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
        return packet_len;
    }
}

// 处理PC->ARM的DVS_FILE_CALIBRATION_WRITE事件
static uint32_t USB_CalibrationWrite(uint8_t *data_in, uint32_t data_len, FrameHeadInfo *frame_head, UserDataHeadInfo *user_head)
{
    (void)frame_head;
    (void)user_head;

    int32_t ret = RET_OK;
    FRESULT fres;
    FIL fil;
    UINT bw;

    usb_printf("[CalibrationWrite] Writing calibration file: %s, size=%u bytes\r\n",
               CALIBRATION_FILE_PATH, data_len);

    // 确保目录存在
    fres = f_mkdir(CALIBRATION_DIR_PATH);
    // 忽略目录已存在的错误（FR_EXIST）
    if (fres != FR_OK && fres != FR_EXIST)
    {
        usb_printf("[CalibrationWrite] f_mkdir failed: %d\r\n", fres);
        ret = -1;
        goto send_reply;
    }

    if (data_len == 0)
    {
        // 数据长度为0时删除文件
        usb_printf("[CalibrationWrite] Clearing calibration file\r\n");
        ret = clear_file_content(CALIBRATION_FILE_PATH);
        if (ret != RET_OK)
        {
            usb_printf("[CalibrationWrite] Failed to clear file\r\n");
        }
    }
    else
    {
        // 写入文件
        fres = f_open(&fil, CALIBRATION_FILE_PATH, FA_CREATE_ALWAYS | FA_WRITE);
        if (fres != FR_OK)
        {
            usb_printf("[CalibrationWrite] f_open failed: %d\r\n", fres);
            ret = -2;
            goto send_reply;
        }

        fres = f_write_dma_safe(&fil, data_in, data_len, &bw);
        if (fres != FR_OK || bw != data_len)
        {
            usb_printf("[CalibrationWrite] f_write failed: res=%d written=%u expected=%u\r\n",
                       fres, bw, data_len);
            f_close(&fil);
            ret = -3;
            goto send_reply;
        }

        fres = f_close(&fil);
        if (fres != FR_OK)
        {
            usb_printf("[CalibrationWrite] f_close failed: %d\r\n", fres);
            ret = -4;
            goto send_reply;
        }

        usb_printf("[CalibrationWrite] Success: wrote %u bytes\r\n", bw);
    }

send_reply:
    // 构造应答帧
    ;
    FrameHeadInfo reply_frame_head = create_default_frame_head(0);
    UserDataHeadInfo reply_user_head = {0};
    reply_user_head.nIsValidFlag = 0x12345678;
    reply_user_head.nEventID = DVS_FILE_CALIBRATION_WRITE_OK;
    reply_user_head.nSourceType = SOURCE_TYPE_NO_DATA;
    reply_user_head.nDestinationID = DESTINATION_ARM_TO_PC;
    reply_user_head.nDataLength = 0;
    reply_user_head.nNanoSecond = SoftTimeGetEpochNanosecond();
    reply_user_head.nParameters0 = (ret != RET_OK) ? -1 : RET_OK;

    uint32_t packet_len = 0;
    pack_data(NULL, 0, &reply_user_head, &reply_frame_head, &packet_len);
    return packet_len;
}
