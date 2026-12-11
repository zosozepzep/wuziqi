#ifndef GOMOKU_SEARCH_POSITION_H
#define GOMOKU_SEARCH_POSITION_H
#include "gomoku/ai.h"
#include "nn.h"

#define POSITION_NN_PENDING_MAX 256

typedef struct {
    Move move;
    unsigned char stone;
    unsigned char prev_stone;
} PositionNnPending;

typedef struct {
    Board board;
    const RuleSet *rules;
    EvaluationWeights weights;
    int incremental;
    int fast_threats, cache_wins;
    int window_ordering; /* Set by the caller after position_init; 0 = contiguous-run ordering. */
    uint64_t hash;
    unsigned short neighbors[GOMOKU_MAX_CELLS];
    unsigned short neighbors_wide[GOMOKU_MAX_CELLS]; /* square3_line4 (3-cell box + 4-cell lines). */
    unsigned char wins[2][GOMOKU_MAX_CELLS];
    int win_count[2];
    int lines[4][2 * GOMOKU_MAX_SIZE - 1];
    int evaluation;
    SearchResult *stats;
    int use_nn; /* Set by position_enable_nn: the network replaces evaluation and ordering. */
    int nn_pending_count;
    PositionNnPending nn_pending[POSITION_NN_PENDING_MAX];
    NnState nn;
} SearchPosition;

typedef struct {
    Move move;
    Stone side;
    int evaluation, line_scores[4];
    unsigned short win_changes[84];
    unsigned char win_change_count;
} PositionUndo;

uint64_t position_full_hash(const Board *board);
uint64_t position_key(const SearchPosition *position, Stone side);
/* O(1) Zobrist key after placing `move` of `moved_side`, with `next_side` to move. */
uint64_t position_after_move_key(const SearchPosition *position, Move move, Stone moved_side, Stone next_side);
void position_init(SearchPosition *position, const Board *board, const RuleSet *rules,
                   const EvaluationWeights *weights, int incremental, int fast_threats, SearchResult *stats);
/* Call right after position_init to evaluate and order moves with the network. */
void position_enable_nn(SearchPosition *position);
void position_make(SearchPosition *position, Move move, Stone side, PositionUndo *undo);
void position_unmake(SearchPosition *position, const PositionUndo *undo);
/* Ultra-fast make/unmake for internal VCF: updates board, hash, and win_count only.
 * Must always be balanced before returning to normal search or NN evaluation. */
void position_make_vcf(SearchPosition *position, Move move, Stone side, PositionUndo *undo);
void position_unmake_vcf(SearchPosition *position, const PositionUndo *undo);
/* Fast make/unmake for VCT/VCF solvers: updates board, hash, 5x5 neighbors, win_count,
 * and raw NN pattern bitmaps (skips 128-dim NN cell_sum/acc and neighbors_wide).
 * Must always be balanced before returning to full NN evaluation. */
void position_make_vct(SearchPosition *position, Move move, Stone side, PositionUndo *undo);
void position_unmake_vct(SearchPosition *position, const PositionUndo *undo);
int position_wins(SearchPosition *position, Stone side, Move *moves);
int position_nearby(const SearchPosition *position, Move move);
int position_nearby_wide(const SearchPosition *position, Move move);
int position_evaluate(SearchPosition *position, Stone side);
/* Static ordering score of an empty point for side, per window_ordering. */
int position_move_order(SearchPosition *position, Move move, Stone side);
/* Lightweight static ordering score for VCT/VCF (uses linear NN table when NN is enabled). */
int position_move_order_fast(const SearchPosition *position, Move move, Stone side);
int position_line_index(const Board *board, Move move, int direction);
#endif
