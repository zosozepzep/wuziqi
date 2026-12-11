#ifndef GOMOKU_AI_H
#define GOMOKU_AI_H

#include "gomoku/rules.h"
#include "gomoku/evaluate.h"
#include <stdint.h>
#include <stddef.h>

#define AI_MAX_DEPTH 32
#define AI_MATE_SCORE 10000000
#define AI_MAX_VCF_DEPTH 12
#define AI_MAX_PV 72

typedef uint64_t (*AIClock)(void *context); /* Monotonic milliseconds. */

typedef struct {
    int max_depth;
    int max_candidates; /* 0 = all nearby candidates. Tactical moves never truncated. */
    uint64_t time_limit_ms; /* 0 = disabled. */
    uint64_t node_limit; /* 0 = disabled. */
    AIClock now_ms; /* Required when time_limit_ms > 0. */
    void *clock_context;
    int tt_mb; /* 0 disables; table is scoped to this decision and configuration. */
    int use_ordering; /* TT/PV/history ordering AFTER deterministic candidate selection. */
    int use_incremental; /* Incremental evaluation/neighborhood/local-rule threat cache. */
    int vcf_depth; /* Maximum attacker moves; 0 disables. */
    uint64_t vcf_nodes; /* Local cap, also charged to node_limit. 0 disables. */
    int use_fast_threats; /* Exact fast win queries/cache and necessary VCF filter. */
    int use_window_ordering; /* Order moves by five-point windows (sees broken fours); 0 = v0.5.2 runs. */
    int keep_fours; /* Four-making moves survive the max_candidates cut. */
    /* Check a winning-level root score against an opponent VCF after the
     * chosen move; refuted moves are excluded and the search restarts. Losing
     * scores no longer end iteration early. Independent of vcf_depth. */
    int verify_wins;
    /* Evaluate positions and order moves with the embedded network instead of
     * the hand-written patterns. Wins, blocks and legality stay with the rules. */
    int use_nn;
    /* Forcing search with fours and open threes at the root: look for an own
     * win first, and reject moves after which the opponent has one.
     * vct_depth counts attacker moves, 0 disables; vct_nodes caps each search. */
    int vct_depth;
    uint64_t vct_nodes;
    /* Modern Alpha-Beta search: PVS, aspiration windows, LMR, depth>= TT
     * cutoffs, persistent TT across moves, single-reply extensions, and
     * conservative shallow pruning. 0 preserves legacy fixed-depth equivalence. */
    int use_modern_search;
    /* Worker threads for Lazy SMP in modern search (0 or 1 = single-threaded, up to 16). */
    int threads;
} SearchLimits;

typedef enum { AI_OK = 0, AI_NO_MOVE, AI_INVALID_ARGUMENT } AIStatus;
typedef enum { AI_STOP_DEPTH = 0, AI_STOP_TIME, AI_STOP_NODES, AI_STOP_TACTIC, AI_STOP_VCF } SearchStop;
typedef enum { VCF_NOT_FOUND = 0, VCF_WIN, VCF_UNKNOWN, VCF_UNSUPPORTED, VCF_DISABLED } VcfStatus;

typedef struct {
    VcfStatus status;
    Move line[AI_MAX_PV]; /* Representative forced line, including the final win. */
    int length;
    uint64_t nodes;
} VcfResult;

typedef struct {
    Move move;
    int score; /* From the requested side's perspective. */
    int completed_depth; /* 0 = no iteration completed; inspect stop for VCF vs fallback. */
    uint64_t nodes;
    uint64_t elapsed_ms;
    SearchStop stop;
    uint64_t tt_probes, tt_hits, tt_cutoffs, beta_cutoffs;
    uint64_t threat_checks, eval_calls, line_updates, generated_moves;
    uint64_t vcf_nodes;
    size_t tt_bytes;
    VcfStatus vcf_status;
    Move pv[AI_MAX_PV];
    int pv_length;
    uint64_t fast_win_checks, vcf_candidates, vcf_filtered, vcf_attack_checks;
    uint64_t kept_fours; /* Moves retained past the candidate cut because they make a four. */
    int verify_rejections; /* Root moves refuted by an opponent VCF in this decision. */
    uint64_t vct_nodes;
    int vct_rejections; /* Root moves dropped because the opponent's forcing search found a win. */
    int seldepth; /* Maximum selective search ply reached in this decision. */
} SearchResult;

SearchLimits ai_default_limits(void); /* No clock dependency; time disabled. */
const char *search_stop_name(SearchStop stop);
/* Board remains unchanged. Initialize/modify it through the board API.
 * Historical turn counts and imported-position consistency are not validated.
 * Existing terminal positions return AI_NO_MOVE. Weights may be NULL. */
AIStatus ai_choose_move(const Board *board, Stone side, const RuleSet *rules,
                        const SearchLimits *limits, const EvaluationWeights *weights,
                        SearchResult *result);
const char *vcf_status_name(VcfStatus status);
AIStatus ai_find_vcf(const Board *board, Stone side, const RuleSet *rules,
                     const SearchLimits *limits, VcfResult *result);
/* Optional external sorted binary opening book (.gbook, magic "GBK1").
 * Returns 1 on success, 0 on error. When loaded, checked before embedded book. */
int ai_load_opening_book(const char *path);
int ai_opening_book_entries(void);

#endif
