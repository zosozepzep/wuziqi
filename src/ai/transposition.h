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

typedef enum { TT_EMPTY = 0, TT_EXACT, TT_LOWER, TT_UPPER } TTBound;

/* Compact 16-byte lockless slot (Robert Hyatt XOR trick) safe under Lazy SMP. */
typedef struct {
    TTAtomicU64 key_xor;
    TTAtomicU64 data;
} TTSlot;

/* 4-slot 64-byte cache-line aligned bucket for high hit-rate Lazy SMP. */
typedef struct {
    TTSlot slots[4];
} TTBucket;

/* Unpacked transposition entry returned by tt_probe. */
typedef struct {
    uint64_t key;
    int score;
    Move move;
    signed char depth;
    signed char extensions;
    unsigned char bound;
    unsigned char generation;
} TTEntry;

typedef struct {
    void *raw_alloc;
    TTBucket *buckets;
    size_t count; /* Number of buckets (power of 2). */
    size_t mask;
    unsigned char generation;
} TranspositionTable;

void tt_init(TranspositionTable *table, int megabytes);
void tt_destroy(TranspositionTable *table);
void tt_clear(TranspositionTable *table); /* Forget every entry, keep the allocation. */
void tt_new_generation(TranspositionTable *table);
/* Thread-safe lockless probe; returns 1 and fills *out on exact key hit. */
int tt_probe(const TranspositionTable *table, uint64_t key, TTEntry *out);
void tt_store(TranspositionTable *table, uint64_t key, int depth, int extensions,
              int ply, int score, TTBound bound, Move move);
int tt_score(const TTEntry *entry, int ply);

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
