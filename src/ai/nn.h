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
    int size;
    int move_count;
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
    _Alignas(64) int32_t acc[NN_DIM];
    /* Per-cell sum of the 4 directional line feature vectors (before point-wise ReLU). */
    _Alignas(64) int16_t cell_sum[GOMOKU_MAX_CELLS][NN_DIM];
    /* Cached Clipped-ReLU activations in [0..127] per cell; eliminates repeated ReLU in nn_update & nn_policy. */
    _Alignas(64) uint8_t cell_h[GOMOKU_MAX_CELLS][NN_DIM];
#else
    int32_t acc[NN_DIM];
    /* Per-cell sum of the 4 directional line feature vectors (before point-wise ReLU). */
    int16_t cell_sum[GOMOKU_MAX_CELLS][NN_DIM];
    /* Cached Clipped-ReLU activations in [0..127] per cell; eliminates repeated ReLU in nn_update & nn_policy. */
    uint8_t cell_h[GOMOKU_MAX_CELLS][NN_DIM];
#endif
    /* Raw pattern index (base 4, 9 digits) per point and direction (live board). */
    int32_t raw[GOMOKU_MAX_CELLS][4];
    /* Raw pattern index matching cell_sum/cell_h/acc (for lazy feature sync). */
    int32_t feat_raw[GOMOKU_MAX_CELLS][4];
} NnState;

/* 1 when the pattern numbering of this code matches the embedded weights. */
int nn_self_check(void);
void nn_init(NnState *state, const Board *board);
/* Call after the stone at move was placed on or removed from board. */
void nn_update(NnState *state, const Board *board, Move move);
/* Lightweight raw-pattern-only update for VCT/VCF (skips 128-dim cell_sum/acc).
 * Calls must be strictly balanced with reverse updates before calling nn_evaluate/nn_policy. */
void nn_update_raw(NnState *state, const Board *board, Move move);
/* Update feature accumulators (feat_raw, cell_sum, cell_h, acc) for a single cell change. */
void nn_update_feat(NnState *state, Move move, int stone);
/* Score for the side to move, clamped to +-1000000. */
int nn_evaluate(const NnState *state, Stone side);
/* Raw value-head output before scaling; for tests. */
int nn_output(const NnState *state, Stone side);
/* Bit flags for O(1) threat classification at an empty cell from its 4 line patterns. */
#define NN_FLAG_BLACK_FOUR       (1u << 0)
#define NN_FLAG_BLACK_OPEN_FOUR  (1u << 1)
#define NN_FLAG_BLACK_OPEN_THREE (1u << 2)
#define NN_FLAG_WHITE_FOUR       (1u << 3)
#define NN_FLAG_WHITE_OPEN_FOUR  (1u << 4)
#define NN_FLAG_WHITE_OPEN_THREE (1u << 5)
#define NN_FLAG_BLACK_WIN        (1u << 6)
#define NN_FLAG_WHITE_WIN        (1u << 7)

/* Ordering score of an empty point for the side to move. */
int nn_policy(const NnState *state, Move move, Stone side);
/* Ultra-fast linear-only policy score (4 table lookups, for VCT/VCF move ordering). */
int nn_policy_linear(const NnState *state, Move move, Stone side);
/* O(1) union of threat flags across the four lines centred on move. */
unsigned nn_cell_flags(const NnState *state, Move move);
/* O(1) check whether move creates at least two four-completion points (open four or double four). */
int nn_cell_has_two_four_points(const NnState *state, Move move, Stone side);

#endif
