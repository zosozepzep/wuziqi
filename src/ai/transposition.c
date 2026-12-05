#include "transposition.h"
#include <stdlib.h>
#include <string.h>

void tt_init(TranspositionTable *table, int megabytes)
{
    size_t capacity = (size_t)megabytes * 1024 * 1024 / sizeof(TTEntry);
    table->entries = NULL;
    table->count = 0;
    if (!capacity) return;
    table->entries = (TTEntry *)calloc(capacity, sizeof(TTEntry));
    if (table->entries) table->count = capacity;
}
void tt_destroy(TranspositionTable *table)
{
    free(table->entries);
    table->entries = NULL;
    table->count = 0;
}
void tt_clear(TranspositionTable *table)
{
    if (table->count) memset(table->entries, 0, table->count * sizeof(TTEntry));
}
const TTEntry *tt_lookup(const TranspositionTable *table, uint64_t key)
{
    const TTEntry *entry;
    if (!table->count) return NULL;
    entry = &table->entries[key % table->count];
    return entry->bound && entry->key == key ? entry : NULL;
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
    TTEntry *entry;
    if (!table->count) return;
    entry = &table->entries[key % table->count];
    if (entry->bound && entry->key != key && entry->depth > depth) return;
    entry->key = key;
    entry->depth = (short)depth;
    entry->extensions = (short)extensions;
    entry->score = score > AI_MATE_SCORE / 2 ? score + ply : score < -AI_MATE_SCORE / 2 ? score - ply : score;
    entry->move = move;
    entry->bound = (unsigned char)bound;
}
