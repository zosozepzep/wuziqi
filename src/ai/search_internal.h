#ifndef GOMOKU_SEARCH_INTERNAL_H
#define GOMOKU_SEARCH_INTERNAL_H
#include "position.h"

typedef struct {
    const SearchLimits *limits;
    SearchResult *stats;
    uint64_t started;
    uint64_t soft_limit_ms; /* 0 = use limits->time_limit_ms */
    uint32_t clock_ticks; /* Throttles expensive OS clock queries in timed modern search. */
    volatile int *shared_stop; /* Optional atomic/volatile stop flag shared across SMP threads. */
    int aborted;
    SearchStop stop;
} SearchBudget;

int budget_check(SearchBudget *budget);
int budget_enter(SearchBudget *budget);
void vcf_search(SearchPosition *position, Stone side, SearchBudget *budget,
                int depth, uint64_t node_cap, uint64_t time_cap_ms, VcfResult *result);
/* Ultra-lightweight internal VCF for Alpha-Beta interior/leaf nodes (skips NN updates).
 * Returns 1 if a proven VCF win is found (writing first move & ply length), 0 otherwise. */
int vcf_quick_win(SearchPosition *position, Stone side, SearchBudget *budget,
                  int max_depth, int node_cap, Move *out_move, int *out_length);
/* Like vcf_search, but the attacker may also play open threes. depth counts
 * attacker moves. A reported win is strong evidence, not a proof. */
typedef struct VctTable VctTable;
VctTable *vct_table_create(void);
void vct_table_destroy(VctTable *table);
void vct_search(SearchPosition *position, Stone side, SearchBudget *budget,
                int depth, uint64_t node_cap, uint64_t time_cap_ms, VcfResult *result);
/* Thread-safe VCT variant that owns a private DF-PN table (for SMP workers). */
void vct_search_isolated(SearchPosition *position, Stone side, SearchBudget *budget,
                         int depth, uint64_t node_cap, uint64_t time_cap_ms, VcfResult *result);
/* Thread-safe VCT variant reusing a caller-owned private DF-PN table with O(1) epoch reset. */
void vct_search_with_table(SearchPosition *position, Stone side, SearchBudget *budget,
                           int depth, uint64_t node_cap, uint64_t time_cap_ms,
                           VctTable *table, VcfResult *result);
#endif
