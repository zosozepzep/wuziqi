#ifndef GOMOKU_SEARCH_POSITION_H
#define GOMOKU_SEARCH_POSITION_H
#include "gomoku/ai.h"
#include "nn.h"

typedef struct {
    Board board;
    const RuleSet *rules;
    EvaluationWeights weights;
    int incremental;
    int fast_threats, cache_wins;
    int window_ordering; /* Set by the caller after position_init; 0 = contiguous-run ordering. */
    uint64_t hash;
    unsigned short neighbors[GOMOKU_MAX_CELLS];
    unsigned char wins[2][GOMOKU_MAX_CELLS];
    int win_count[2];
    int lines[4][2 * GOMOKU_MAX_SIZE - 1];
    int evaluation;
    SearchResult *stats;
    int use_nn; /* Set by position_enable_nn: the network replaces evaluation and ordering. */
    NnState nn;
} SearchPosition;

typedef struct {
    Move move;
    Stone side;
    int evaluation, line_scores[4], win_count[2];
    unsigned char wins[2][GOMOKU_MAX_CELLS];
} PositionUndo;

uint64_t position_full_hash(const Board *board);
uint64_t position_key(const SearchPosition *position, Stone side);
void position_init(SearchPosition *position, const Board *board, const RuleSet *rules,
                   const EvaluationWeights *weights, int incremental, int fast_threats, SearchResult *stats);
/* Call right after position_init to evaluate and order moves with the network. */
void position_enable_nn(SearchPosition *position);
void position_make(SearchPosition *position, Move move, Stone side, PositionUndo *undo);
void position_unmake(SearchPosition *position, const PositionUndo *undo);
int position_wins(SearchPosition *position, Stone side, Move *moves);
int position_nearby(const SearchPosition *position, Move move);
int position_evaluate(SearchPosition *position, Stone side);
/* Static ordering score of an empty point for side, per window_ordering. */
int position_move_order(const SearchPosition *position, Move move, Stone side);
int position_line_index(const Board *board, Move move, int direction);
#endif
