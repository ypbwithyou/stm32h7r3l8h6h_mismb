#include "slidingWindowReceiver_c.h"
#include <string.h>
#include "usbd_cdc_if.h"
#include "./MALLOC/malloc.h"
/* =============== 工具函数 =============== */

static uint32_t read_u32_be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static uint32_t read_u32_le(const uint8_t *p)
{
    return ((uint32_t)p[3] << 24) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[1] << 8) |
           (uint32_t)p[0];
}

/* =============== SPSC 帧队列（独立全局，HyperRAM/SRAMEX） ===============
 * 生产者 = USB 接收中断（swr_fifo_push 写 tail）；消费者 = 主循环（SWR_PopFrame 写 head）。
 * 解析出的完整帧【拷贝】入独立槽位，与接收缓冲彻底解耦：缓冲可自由整理/复位，
 * 不会因缓冲移动使已入队帧失效。
 * 留一槽空规避 head/tail 竞争 → 无锁、无需关中断。
 * HyperRAM 为内存映射访问（LDR/STR 单指令原子），中断与主循环并发由 CPU 串行化，
 * 安全（RX 缓冲本就在 HyperRAM 且由中断写入，已长期验证）。 */
#define SWR_FIFO_DEPTH 8                                    /* 队列深度：burst 期间缓存多帧（download burst 约 6 帧，8 足够） */
#define SWR_FIFO_SLOT  (256 * 1024)                         /* 单帧上限 256KB：远超“几十KB”大包指令；若最大帧更大只需调大此值 */
#define SWR_SLOT_STRIDE (sizeof(uint32_t) + SWR_FIFO_SLOT)  /* 槽步长：len + data */

typedef struct
{
    volatile uint32_t head; /* 消费者(主循环)独占写 */
    volatile uint32_t tail; /* 生产者(USB中断)独占写 */
    uint32_t slot_size;
    uint32_t depth;
} SWR_FifoHdr;

static SWR_FifoHdr *s_rx_fifo = NULL; /* 独立全局，不进入接收器结构体 */

static inline uint8_t *swr_fifo_base(const SWR_FifoHdr *h)
{
    return (uint8_t *)h + sizeof(SWR_FifoHdr);
}

static inline uint32_t *swr_fifo_len(const SWR_FifoHdr *h, uint32_t i)
{
    return (uint32_t *)(swr_fifo_base(h) + i * SWR_SLOT_STRIDE);
}

static inline uint8_t *swr_fifo_data(const SWR_FifoHdr *h, uint32_t i)
{
    return swr_fifo_base(h) + i * SWR_SLOT_STRIDE + sizeof(uint32_t);
}

/* 生产者(USB中断)：帧拷贝入队。留一槽空；满则丢弃本帧（超时重传机制兜底）。 */
static void swr_fifo_push(const uint8_t *frame, uint32_t frame_len)
{
    SWR_FifoHdr *h = s_rx_fifo;
    if (h == NULL || frame_len > SWR_FIFO_SLOT)
    {
        return;
    }
    const uint32_t next_tail = (h->tail + 1) % h->depth;
    if (next_tail == h->head)
    {
        return; /* 满 */
    }
    *swr_fifo_len(h, h->tail) = frame_len;
    memcpy(swr_fifo_data(h, h->tail), frame, frame_len);
    __DMB(); /* 先写满槽数据，再发布 tail（release 语义） */
    h->tail = next_tail;
}

/* =============== 初始化 =============== */

void SWR_Init(
    SlidingWindowReceiver_C *r,
    SWR_FrameCallback cb,
    void *ctx)
{
    r->buffer = (uint8_t *)mymalloc(SRAMEX, SWR_BUFFER_SIZE);
    if (!r->buffer)
    {
        return;
    }
    r->read_pos = 0;
    r->write_pos = 0;
    r->on_frame = cb;
    r->frame_flag = 0;
    r->user_ctx = ctx;

    /* SPSC 帧队列（HyperRAM/SRAMEX）。调用时序：IdaDeviceInit 中 hyperram_init()
     * 与 my_mem_init(SRAMEX) 先于 usb_init()→USBD_Init→CDC_Init→SWR_Init，
     * HyperRAM 已就绪。分配失败则 s_rx_fifo=NULL，解析照常但帧不入队（降级）。 */
    if (s_rx_fifo == NULL)
    {
        s_rx_fifo = (SWR_FifoHdr *)mymalloc(SRAMEX,
                                            sizeof(SWR_FifoHdr) +
                                                SWR_FIFO_DEPTH * SWR_SLOT_STRIDE);
        if (s_rx_fifo != NULL)
        {
            s_rx_fifo->head = 0;
            s_rx_fifo->tail = 0;
            s_rx_fifo->slot_size = SWR_FIFO_SLOT;
            s_rx_fifo->depth = SWR_FIFO_DEPTH;
        }
    }
}

/* =============== 取帧（消费者 = 主循环，SPSC 无锁） =============== */

uint8_t SWR_PopFrame(
    SlidingWindowReceiver_C *r,
    uint8_t *dst,
    uint32_t dst_size,
    uint32_t *out_len)
{
    (void)r; /* 队列为独立全局 s_rx_fifo */
    SWR_FifoHdr *h = s_rx_fifo;
    if (h == NULL || dst == NULL)
    {
        return 0;
    }

    /* 空判定：head == tail（留一槽空，tail 永不追到 head 造成满歧义） */
    if (h->head == h->tail)
    {
        return 0;
    }

    const uint32_t idx = h->head;
    uint32_t len = *swr_fifo_len(h, idx);
    if (len > dst_size)
    {
        len = dst_size;
    }
    memcpy(dst, swr_fifo_data(h, idx), len);
    if (out_len != NULL)
    {
        *out_len = len;
    }

    __DMB(); /* 确保槽数据读完后再推进 head */
    h->head = (idx + 1) % h->depth;
    return 1;
}

/* =============== 核心解析函数（USB 接收中断上下文） =============== */

void SWR_ProcessBytes(
    SlidingWindowReceiver_C *r,
    const uint8_t *data,
    uint32_t len)
{
    if (r == NULL || r->buffer == NULL)
    {
        return;
    }

    if (!data || len == 0)
        return;

    /* ---------- 写入前空间整理 ----------
     * 帧已拷贝入 SPSC 队列，缓冲可放心压缩/复位（无指针需保护）。 */
    if (r->write_pos + len > SWR_BUFFER_SIZE)
    {
        if (r->read_pos > 0)
        {
            const uint32_t remain = r->write_pos - r->read_pos;
            memmove(r->buffer, r->buffer + r->read_pos, remain);
            r->write_pos = remain;
            r->read_pos = 0;
        }
        else
        {
            r->write_pos = 0;
            r->read_pos = 0;
        }
    }

    memcpy(r->buffer + r->write_pos, data, len);
    r->write_pos += len;

    /* ---------- 解析：完整帧拷贝入 SPSC 队列 ----------
     * 旧单槽设计（frame_flag==1 即丢弃新帧）会在 burst 期间丢帧；
     * 改为每帧拷贝入队，burst 期间多帧全部保留。 */
    while (r->write_pos - r->read_pos >= SWR_FIXED_SIZE)
    {
        uint8_t *p = r->buffer + r->read_pos;

        if (read_u32_be(p) != SWR_HEADER)
        {
            r->read_pos += 1;
            continue;
        }

        const uint32_t payload_len = read_u32_le(p + 20);
        const uint32_t frame_len = SWR_FIXED_SIZE + payload_len;

        if (frame_len > SWR_BUFFER_SIZE)
        {
            r->read_pos += 4;
            continue;
        }

        if (r->write_pos - r->read_pos < frame_len)
        {
            break; /* 帧未完整，等更多数据 */
        }

        if (read_u32_be(p + frame_len - 4) != SWR_TAIL)
        {
            r->read_pos += 4;
            continue;
        }

        swr_fifo_push(p, frame_len); /* 完整帧 → 拷贝入队 */

        r->read_pos += frame_len;
    }

    /* ---------- 缓冲排空复位（帧已入队列，复位安全） ---------- */
    if (r->read_pos == r->write_pos)
    {
        r->read_pos = 0;
        r->write_pos = 0;
    }
}