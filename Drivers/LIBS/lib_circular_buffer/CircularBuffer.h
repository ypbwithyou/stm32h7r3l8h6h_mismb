#ifndef __LIB_CIRCULAR_BUFFER_H
#define __LIB_CIRCULAR_BUFFER_H

#include <stdint.h>
#include <string.h>
#include <stdbool.h>

/*FreeRTOS*********************************************************************************************/

// 循环缓冲区结构体（单生产者/单消费者无锁实现）
// head 仅由写端（采集 ISR）推进，tail 仅由读端（主循环）推进，
// 容量为 2 的幂，用掩码取模，避免写者修改读端字段造成的竞态。
typedef struct {
    char *buffer;               // 缓冲区指针
    int capacity;               // 缓冲区总容量（2 的幂）
    int mask;                   // capacity - 1
    volatile uint32_t head;     // 写端单调递增计数
    volatile uint32_t tail;     // 读端单调递增计数
} CircularBuffer;

/******************************************************************************************************/
// 初始化缓冲区
CircularBuffer* cb_init(int capacity);
// 释放缓冲区
void cb_free(CircularBuffer *cb);
// 判断缓冲区是否为空（线程安全）
bool cb_is_empty(CircularBuffer *cb);
// 判断缓冲区是否已满（线程安全）
bool cb_is_full(CircularBuffer *cb);
// 获取缓冲区数据量（线程安全）
int cb_size(CircularBuffer *cb);
// 获取缓冲区可用空间（线程安全）
int cb_available(CircularBuffer *cb);
// 清空缓冲区（仅采集停止、无并发读写时调用）
void cb_clear(CircularBuffer *cb);
// 向缓冲区写入数据：SPSC 无锁；空间不足时丢弃本次写入并计数
int cb_write(CircularBuffer *cb, const char *data, int len);
// 专用快速写入一个 16 位样本（2 字节，小端），供采集 ISR 使用：
// 容量为 2 的幂且 head 每次 +2，pos 恒为偶数，2 字节永不跨环尾，无需 memcpy；
// 空间不足时丢弃本次写入并累加 g_cb_overflow_cnt，返回 false。
bool cb_write_u16(CircularBuffer *cb, uint16_t value);
// 从缓冲区读取数据（线程安全，支持指定读取字节数）
int cb_read(CircularBuffer *cb, char *data, int len);
// 查看缓冲区数据（不移动读指针，线程安全）
int cb_peek(CircularBuffer *cb, char *data, int len, int offset);
// 获取缓冲区首字节（不移动读指针，线程安全）
int cb_front(CircularBuffer *cb);

#endif // __LIB_CIRCULAR_BUFFER_H
