#ifndef GOMOKU_TRANSPOSITION_H
#define GOMOKU_TRANSPOSITION_H
#include "gomoku/ai.h"

typedef enum { TT_EMPTY = 0, TT_EXACT, TT_LOWER, TT_UPPER } TTBound;
typedef struct {
    uint64_t key;
    int score;
    Move move;
    short depth, extensions;
    unsigned char bound;
} TTEntry;
typedef struct { TTEntry *entries; size_t count; } TranspositionTable;

void tt_init(TranspositionTable *table, int megabytes);
void tt_destroy(TranspositionTable *table);
void tt_clear(TranspositionTable *table); /* Forget every entry, keep the allocation. */
const TTEntry *tt_lookup(const TranspositionTable *table, uint64_t key);
void tt_store(TranspositionTable *table, uint64_t key, int depth, int extensions,
              int ply, int score, TTBound bound, Move move);
int tt_score(const TTEntry *entry, int ply);
#endif
