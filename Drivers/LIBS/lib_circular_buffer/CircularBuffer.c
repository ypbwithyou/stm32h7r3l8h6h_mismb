#include "CircularBuffer.h"
#include <string.h>
#include <stdlib.h>
#include "./SYSTEM/sys/sys.h"
#include "./MALLOC/malloc.h"
#include "collector_processor.h"

// 初始化缓冲区（容量向上取整到 2 的幂）
CircularBuffer *cb_init(int capacity)
{
    CircularBuffer *cb;
    int cap = 2;

    if (capacity < 2)
        capacity = 2;

    while (cap < capacity)
    {
        cap <<= 1;
    }

    cb = (CircularBuffer *)mymalloc(SRAMIN, sizeof(CircularBuffer));
    if (!cb)
        return NULL;

    cb->buffer = (char *)mymalloc(SRAMIN, (uint32_t)cap);
    if (!cb->buffer)
    {
        myfree(SRAMIN, cb);
        return NULL;
    }

    cb->capacity = cap;
    cb->mask = cap - 1;
    cb->head = 0U;
    cb->tail = 0U;

    // 裸机环境下不需要互斥锁，直接返回
    return cb;
}

// 释放缓冲区
void cb_free(CircularBuffer *cb)
{
    if (cb)
    {
        myfree(SRAMIN, cb->buffer);
        myfree(SRAMIN, cb);
    }
}

// 判断缓冲区是否为空
bool cb_is_empty(CircularBuffer *cb)
{
    if (!cb)
        return true;
    return (cb->head == cb->tail);
}

// 判断缓冲区是否已满
bool cb_is_full(CircularBuffer *cb)
{
    if (!cb)
        return false;
    return ((uint32_t)(cb->head - cb->tail) >= (uint32_t)cb->capacity);
}

// 获取缓冲区数据量
int cb_size(CircularBuffer *cb)
{
    uint32_t used;

    if (!cb)
        return 0;

    used = cb->head - cb->tail;
    if (used > (uint32_t)cb->capacity)
        used = (uint32_t)cb->capacity;
    return (int)used;
}

// 获取缓冲区可用空间
int cb_available(CircularBuffer *cb)
{
    if (!cb)
        return 0;
    return cb->capacity - cb_size(cb);
}

// 清空缓冲区（仅在采集停止、无并发读写时调用）
void cb_clear(CircularBuffer *cb)
{
    if (cb)
    {
        cb->head = 0U;
        cb->tail = 0U;
    }
}

// 向缓冲区写入数据：SPSC 无锁；空间不足时丢弃本次写入并计数，绝不修改读端指针
int cb_write(CircularBuffer *cb, const char *data, int len)
{
    uint32_t head;
    uint32_t tail;
    uint32_t used;
    uint32_t pos;
    uint32_t wlen;

    if (!cb || !data || len <= 0)
        return 0;

    // 如果数据长度超过缓冲区容量，只保留最后 capacity 字节
    if (len > cb->capacity)
    {
        data = data + (len - cb->capacity);
        len = cb->capacity;
    }
    wlen = (uint32_t)len;

    head = cb->head;
    tail = cb->tail;
    used = head - tail;

    if (wlen > ((uint32_t)cb->capacity - used))
    {
        g_cb_overflow_cnt++;
        return 0;
    }

    pos = head & (uint32_t)cb->mask;
    if ((pos + wlen) <= (uint32_t)cb->capacity)
    {
        memcpy(cb->buffer + pos, data, wlen);
    }
    else
    {
        uint32_t first = (uint32_t)cb->capacity - pos;
        memcpy(cb->buffer + pos, data, first);
        memcpy(cb->buffer, data + first, (size_t)(wlen - first));
    }

    __DMB();
    cb->head = head + wlen;

    return (int)wlen;
}

// 专用快速写入一个 16 位样本（2 字节，小端）
bool cb_write_u16(CircularBuffer *cb, uint16_t value)
{
    uint32_t head;
    uint32_t tail;
    uint32_t cap;
    uint32_t pos;

    if (!cb)
        return false;

    cap = (uint32_t)cb->capacity;
    head = cb->head;
    tail = cb->tail;

    if ((head - tail) > (cap - 2U))
    {
        g_cb_overflow_cnt++;
        return false;
    }

    /* head 从 0 起每次 +2，capacity 为 2 的幂（偶数），
     * 因此 pos = head & (capacity-1) 恒为偶数且 <= capacity-2，2 字节不会跨尾。 */
    pos = head & (uint32_t)cb->mask;
    cb->buffer[pos] = (char)(value & 0xFFU);
    cb->buffer[pos + 1U] = (char)((value >> 8) & 0xFFU);

    __DMB();
    cb->head = head + 2U;

    return true;
}

// 从缓冲区读取数据：SPSC 无锁，只推进读端 tail
int cb_read(CircularBuffer *cb, char *data, int len)
{
    uint32_t head;
    uint32_t tail;
    uint32_t avail;
    uint32_t rlen;
    uint32_t pos;

    if (!cb || !data || len <= 0)
        return 0;

    head = cb->head;
    __DMB();
    tail = cb->tail;
    avail = head - tail;
    if (avail == 0U)
        return 0;

    rlen = ((uint32_t)len > avail) ? avail : (uint32_t)len;
    pos = tail & (uint32_t)cb->mask;

    if ((pos + rlen) <= (uint32_t)cb->capacity)
    {
        memcpy(data, cb->buffer + pos, rlen);
    }
    else
    {
        uint32_t first = (uint32_t)cb->capacity - pos;
        memcpy(data, cb->buffer + pos, first);
        memcpy(data + first, cb->buffer, (size_t)(rlen - first));
    }

    __DMB();
    cb->tail = tail + rlen;

    return (int)rlen;
}

// 查看缓冲区数据（不移动读指针）
int cb_peek(CircularBuffer *cb, char *data, int len, int offset)
{
    uint32_t head;
    uint32_t tail;
    uint32_t avail;
    uint32_t peek_len;
    uint32_t start_pos;
    uint32_t first;

    if (!cb || !data || len <= 0)
        return 0;

    head = cb->head;
    __DMB();
    tail = cb->tail;
    avail = head - tail;

    if ((offset < 0) || ((uint32_t)offset >= avail))
        return 0;

    peek_len = ((uint32_t)len > (avail - (uint32_t)offset)) ? (avail - (uint32_t)offset) : (uint32_t)len;
    start_pos = (tail + (uint32_t)offset) & (uint32_t)cb->mask;
    first = (uint32_t)cb->capacity - start_pos;

    if (peek_len <= first)
    {
        memcpy(data, cb->buffer + start_pos, peek_len);
    }
    else
    {
        memcpy(data, cb->buffer + start_pos, first);
        memcpy(data + first, cb->buffer, (size_t)(peek_len - first));
    }

    return (int)peek_len;
}

// 获取缓冲区首字节（不移动读指针）
int cb_front(CircularBuffer *cb)
{
    if (!cb)
        return -1;

    if (cb_size(cb) > 0)
    {
        return (unsigned char)cb->buffer[cb->tail & (uint32_t)cb->mask];
    }
    return -1;
}
