#include "transposition.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Bit layout of TTSlot.data (64 bits):
 *   bits  0..25 : biased score (score + 0x2000000, covers +-33,554,431)
 *   bits 26..30 : move.row + 1 (0 = none, 1..19 = 0..18)
 *   bits 31..35 : move.col + 1 (0 = none, 1..19 = 0..18)
 *   bits 36..43 : depth + 128  (signed char)
 *   bits 44..47 : extensions   (0..15)
 *   bits 48..49 : bound        (0..3)
 *   bits 50..57 : generation   (0..255)
 */
#define TT_SCORE_BIAS 33554432

#if TT_USE_C11_ATOMIC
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

static size_t floor_pow2(size_t value)
{
    size_t p = 1;
    if (!value) return 0;
    while (p <= value / 2) p <<= 1;
    return p;
}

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
    /* Allocate with 64-byte alignment padding using portable pure C11 calloc. */
    table->raw_alloc = calloc(capacity * sizeof(TTBucket) + 63u, 1u);
    if (table->raw_alloc) {
        uintptr_t addr = (uintptr_t)table->raw_alloc;
        uintptr_t aligned = (addr + (uintptr_t)63u) & ~(uintptr_t)63u;
        table->buckets = (TTBucket *)aligned;
        table->count = capacity;
        table->mask = capacity - 1;
    }
}

void tt_destroy(TranspositionTable *table)
{
    free(table->raw_alloc);
    table->raw_alloc = NULL;
    table->buckets = NULL;
    table->count = 0;
    table->mask = 0;
    table->generation = 0;
}

void tt_clear(TranspositionTable *table)
{
    if (table->count) memset(table->buckets, 0, table->count * sizeof(TTBucket));
    table->generation = 1;
}

void tt_new_generation(TranspositionTable *table)
{
    if (!table->count) return;
    if (++table->generation == 0) tt_clear(table);
}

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

int tt_score(const TTEntry *entry, int ply)
{
    if (entry->score > AI_MATE_SCORE / 2) return entry->score - ply;
    if (entry->score < -AI_MATE_SCORE / 2) return entry->score + ply;
    return entry->score;
}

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
