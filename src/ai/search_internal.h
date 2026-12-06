#ifndef GOMOKU_SEARCH_INTERNAL_H
#define GOMOKU_SEARCH_INTERNAL_H
#include "position.h"

typedef struct {
    const SearchLimits *limits;
    SearchResult *stats;
    uint64_t started;
    int aborted;
    SearchStop stop;
} SearchBudget;

int budget_check(SearchBudget *budget);
int budget_enter(SearchBudget *budget);
void vcf_search(SearchPosition *position, Stone side, SearchBudget *budget,
                int depth, uint64_t node_cap, uint64_t time_cap_ms, VcfResult *result);
/* Like vcf_search, but the attacker may also play open threes. depth counts
 * attacker moves. A reported win is strong evidence, not a proof. */
void vct_search(SearchPosition *position, Stone side, SearchBudget *budget,
                int depth, uint64_t node_cap, uint64_t time_cap_ms, VcfResult *result);
#endif
