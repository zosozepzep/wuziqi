/* 线程安全的 64 字节对齐 4 槽位无锁置换表接口，支持多线程 Lazy SMP 共享缓存。 */
#ifndef GOMOKU_TRANSPOSITION_H
#define GOMOKU_TRANSPOSITION_H
#include "gomoku/ai.h"
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_ATOMICS__) && !defined(_MSC_VER)
#include <stdatomic.h>
#define TT_USE_C11_ATOMIC 1
typedef _Atomic uint64_t TTAtomicU64;
#else
#define TT_USE_C11_ATOMIC 0
typedef uint64_t TTAtomicU64;
#endif

/* 置换表节点分值边界类型：空、精确值、下界、上界 */
typedef enum { TT_EMPTY = 0, TT_EXACT, TT_LOWER, TT_UPPER } TTBound;

/* 16 字节紧凑无锁槽位：使用键值与数据异或（XOR）校验防止并发读写不一致 */
typedef struct {
    TTAtomicU64 key_xor;
    TTAtomicU64 data;
} TTSlot;

/* 64 字节缓存行对齐的 4 槽位置换表桶，降低哈希冲突并提升多线程命中率 */
typedef struct {
    TTSlot slots[4];
} TTBucket;

/* tt_probe 解包后的置换表条目视图 */
typedef struct {
    uint64_t key;
    int score;
    Move move;
    signed char depth;
    signed char extensions;
    unsigned char bound;
    unsigned char generation;
} TTEntry;

/* 置换表主控结构：管理对齐内存块、桶数量（2 的幂次）及搜索代龄 */
typedef struct {
    void *raw_alloc;
    TTBucket *buckets;
    size_t count;
    size_t mask;
    unsigned char generation;
} TranspositionTable;

/* 按指定兆字节容量分配并初始化置换表 */
void tt_init(TranspositionTable *table, int megabytes);
/* 释放置换表底层内存 */
void tt_destroy(TranspositionTable *table);
/* 清空全部表项内容，但保留已分配的内存空间 */
void tt_clear(TranspositionTable *table);
/* 递增搜索代龄，使旧手残留条目在替换策略中自然让位 */
void tt_new_generation(TranspositionTable *table);
/* 无锁并发查询：精确匹配 key 时返回 1 并填充 out */
int tt_probe(const TranspositionTable *table, uint64_t key, TTEntry *out);
/* 按深度与代龄权重写入或替换槽位，并归一化绝杀步数分值 */
void tt_store(TranspositionTable *table, uint64_t key, int depth, int extensions,
              int ply, int score, TTBound bound, Move move);
/* 将表项中的归一化分值按当前搜索层数 ply 还原 */
int tt_score(const TTEntry *entry, int ply);

/* 向 CPU 发出对应桶地址的硬件缓存预取提示，降低主循环访存延迟 */
static inline void tt_prefetch(const TranspositionTable *table, uint64_t key)
{
#if defined(__GNUC__) || defined(__clang__)
    if (table && table->buckets)
        __builtin_prefetch(&table->buckets[key & table->mask], 0, 1);
#else
    (void)table;
    (void)key;
#endif
}
#endif
