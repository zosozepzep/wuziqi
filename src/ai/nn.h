#ifndef GOMOKU_NN_H
#define GOMOKU_NN_H

#include "gomoku/board.h"
#include "nn_weights.h"

/* Line-pattern network. Every point contributes, for each of the four
 * directions, the feature vector of the 9-cell line pattern centred on it.
 * The sum of all vectors (the accumulator) feeds a small fully connected
 * value head; a per-pattern scalar gives the move score. A stone changes at
 * most 36 patterns, so the accumulator is updated incrementally.
 * All arithmetic is integer; training/intref.py is the reference. */
typedef struct {
    int32_t acc[NN_DIM];
    /* Raw pattern index (base 4, 9 digits) per point and direction. */
    int32_t raw[GOMOKU_MAX_CELLS][4];
} NnState;

/* 1 when the pattern numbering of this code matches the embedded weights. */
int nn_self_check(void);
void nn_init(NnState *state, const Board *board);
/* Call after the stone at move was placed on or removed from board. */
void nn_update(NnState *state, const Board *board, Move move);
/* Score for the side to move, clamped to +-1000000. */
int nn_evaluate(const NnState *state, Stone side);
/* Raw value-head output before scaling; for tests. */
int nn_output(const NnState *state, Stone side);
/* Ordering score of an empty point for the side to move. */
int nn_policy(const NnState *state, Move move, Stone side);

#endif
