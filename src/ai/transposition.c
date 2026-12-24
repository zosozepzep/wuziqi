/* 64 字节对齐 4 槽位无锁共享置换表实现：采用 C11 原子操作与 XOR 校验保证多线程读取一致性。 */
#include "transposition.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* TTSlot.data 的 64 位紧凑位域布局：
 *   bits  0..25 : 偏移分值（score + 0x2000000，覆盖 +-33,554,431）
 *   bits 26..30 : move.row + 1（0 表示无着法，1..19 对应 0..18）
 *   bits 31..35 : move.col + 1（0 表示无着法，1..19 对应 0..18）
 *   bits 36..43 : depth + 128（有符号深度）
 *   bits 44..47 : extensions（已用延伸层数，0..15）
 *   bits 48..49 : bound（边界类型，0..3）
 *   bits 50..57 : generation（搜索代龄，0..255）
 */
#define TT_SCORE_BIAS 33554432

#if TT_USE_C11_ATOMIC
/* 使用 relaxed 内存序原子读写 64 位字段，兼顾并发安全与缓存访问性能 */
static uint64_t tt_load_u64(const TTAtomicU64 *p)
{
    return atomic_load_explicit((TTAtomicU64 *)p, memory_order_relaxed);
}
static void tt_store_u64(TTAtomicU64 *p, uint64_t v)
{
    atomic_store_explicit(p, v, memory_order_relaxed);
}
#else
static uint64_t tt_load_u64(const TTAtomicU64 *p) { return *(const volatile uint64_t *)p; }
static void tt_store_u64(TTAtomicU64 *p, uint64_t v) { *(volatile uint64_t *)p = v; }
#endif

/* 将条目各字段打包进单个 64 位整型 */
static uint64_t pack_entry(int score, Move move, int depth, int extensions,
                           TTBound bound, unsigned char generation)
{
    uint64_t s = (uint64_t)(uint32_t)(score + TT_SCORE_BIAS) & UINT64_C(0x3ffffff);
    uint64_t r = (uint64_t)(unsigned)(move.row < 0 ? 0 : move.row + 1) & UINT64_C(0x1f);
    uint64_t c = (uint64_t)(unsigned)(move.col < 0 ? 0 : move.col + 1) & UINT64_C(0x1f);
    int clamped_d = depth > 127 ? 127 : depth < -128 ? -128 : depth;
    uint64_t d = (uint64_t)(unsigned)(clamped_d + 128) & UINT64_C(0xff);
    uint64_t e = (uint64_t)(unsigned)(extensions < 0 ? 0 : extensions > 15 ? 15 : extensions) & UINT64_C(0x0f);
    uint64_t b = (uint64_t)(unsigned)bound & UINT64_C(0x03);
    uint64_t g = (uint64_t)(unsigned)generation & UINT64_C(0xff);
    return s | (r << 26) | (c << 31) | (d << 36) | (e << 44) | (b << 48) | (g << 50);
}

/* 从 64 位紧凑编码解包还原出 TTEntry 结构 */
static void unpack_entry(uint64_t key, uint64_t data, TTEntry *out)
{
    int r = (int)((data >> 26) & 0x1fu) - 1;
    int c = (int)((data >> 31) & 0x1fu) - 1;
    out->key = key;
    out->score = (int)(data & UINT64_C(0x3ffffff)) - TT_SCORE_BIAS;
    out->move.row = r;
    out->move.col = c;
    out->depth = (signed char)((int)((data >> 36) & 0xffu) - 128);
    out->extensions = (signed char)((data >> 44) & 0x0fu);
    out->bound = (unsigned char)((data >> 48) & 0x03u);
    out->generation = (unsigned char)((data >> 50) & 0xffu);
}

/* 向下取整为不超过 value 的最大 2 的幂次，用于位掩码快速寻址 */
static size_t floor_pow2(size_t value)
{
    size_t p = 1;
    if (!value) return 0;
    while (p <= value / 2) p <<= 1;
    return p;
}

/* 分配并初始化 64 字节对齐的置换表空间（纯 C11 手动对齐，确保跨平台兼容） */
void tt_init(TranspositionTable *table, int megabytes)
{
    size_t raw = (size_t)megabytes * 1024 * 1024 / sizeof(TTBucket);
    size_t capacity = floor_pow2(raw);
    table->raw_alloc = NULL;
    table->buckets = NULL;
    table->count = 0;
    table->mask = 0;
    table->generation = 1;
    if (!capacity) return;
    /* 额外预留 63 字节并在对齐边界起址，使每个 TTBucket 严格落在单个 64 字节缓存行内 */
    table->raw_alloc = calloc(capacity * sizeof(TTBucket) + 63u, 1u);
    if (table->raw_alloc) {
        uintptr_t addr = (uintptr_t)table->raw_alloc;
        uintptr_t aligned = (addr + (uintptr_t)63u) & ~(uintptr_t)63u;
        table->buckets = (TTBucket *)aligned;
        table->count = capacity;
        table->mask = capacity - 1;
    }
}

/* 释放置换表内存 */
void tt_destroy(TranspositionTable *table)
{
    free(table->raw_alloc);
    table->raw_alloc = NULL;
    table->buckets = NULL;
    table->count = 0;
    table->mask = 0;
    table->generation = 0;
}

/* 清零表项内容并重置代龄 */
void tt_clear(TranspositionTable *table)
{
    if (table->count) memset(table->buckets, 0, table->count * sizeof(TTBucket));
    table->generation = 1;
}

/* 推进搜索代龄；代龄回绕归零时整表清空以防陈旧条目误判为新代 */
void tt_new_generation(TranspositionTable *table)
{
    if (!table->count) return;
    if (++table->generation == 0) tt_clear(table);
}

/* 无锁遍历 4 槽位桶并通过 (key_xor ^ data) == key 校验读取完整性 */
int tt_probe(const TranspositionTable *table, uint64_t key, TTEntry *out)
{
    const TTBucket *bucket;
    int i;
    if (!table->count) return 0;
    bucket = &table->buckets[key & table->mask];
    for (i = 0; i < 4; ++i) {
        uint64_t data = tt_load_u64(&bucket->slots[i].data);
        uint64_t kx = tt_load_u64(&bucket->slots[i].key_xor);
        if ((kx ^ data) == key && ((data >> 48) & 0x03u) != TT_EMPTY) {
            unpack_entry(key, data, out);
            return 1;
        }
    }
    return 0;
}

/* 将表内存储的相对根绝杀分还原为当前 ply 视角的实际分值 */
int tt_score(const TTEntry *entry, int ply)
{
    if (entry->score > AI_MATE_SCORE / 2) return entry->score - ply;
    if (entry->score < -AI_MATE_SCORE / 2) return entry->score + ply;
    return entry->score;
}

/* 写入置换表：优先更新同键条目，否则选择空槽或（深度 - 8*代龄差）最低的槽位替换 */
void tt_store(TranspositionTable *table, uint64_t key, int depth, int extensions,
              int ply, int score, TTBound bound, Move move)
{
    TTBucket *bucket;
    uint64_t packed;
    int stored_score, i, empty_idx = -1, victim_idx = 0, worst_val = 1000000;
    unsigned char gen = table->generation;
    if (!table->count) return;
    bucket = &table->buckets[key & table->mask];
    stored_score = score > AI_MATE_SCORE / 2 ? score + ply : score < -AI_MATE_SCORE / 2 ? score - ply : score;
    packed = pack_entry(stored_score, move, depth, extensions, bound, gen);

    for (i = 0; i < 4; ++i) {
        uint64_t d = tt_load_u64(&bucket->slots[i].data);
        uint64_t kx = tt_load_u64(&bucket->slots[i].key_xor);
        int b = (int)((d >> 48) & 0x03u);
        if (b == TT_EMPTY) {
            if (empty_idx < 0) empty_idx = i;
            continue;
        }
        if ((kx ^ d) == key) {
            unsigned char g = (unsigned char)((d >> 50) & 0xffu);
            int old_depth = (int)((d >> 36) & 0xffu) - 128;
            if (g != gen || depth >= old_depth - 2 || bound == TT_EXACT) {
                tt_store_u64(&bucket->slots[i].data, packed);
                tt_store_u64(&bucket->slots[i].key_xor, key ^ packed);
            }
            return;
        }
        {
            unsigned char g = (unsigned char)((d >> 50) & 0xffu);
            int old_depth = (int)((d >> 36) & 0xffu) - 128;
            int age_dist = (int)(unsigned char)(gen - g);
            int val = old_depth - 8 * age_dist;
            if (val < worst_val) {
                worst_val = val;
                victim_idx = i;
            }
        }
    }
    i = empty_idx >= 0 ? empty_idx : victim_idx;
    tt_store_u64(&bucket->slots[i].data, packed);
    tt_store_u64(&bucket->slots[i].key_xor, key ^ packed);
}
