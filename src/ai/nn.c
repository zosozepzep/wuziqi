#include "nn.h"

#define NN_SPAN 9
#define NN_HALF 4
#define NN_RAW_COUNT (1 << (2 * NN_SPAN))
#define NN_OFF_BOARD 3
#define NN_SCORE_LIMIT 1000000

/* Fails to compile when the generated table and NN_PATTERNS disagree. */
typedef char nn_canon_size_check[sizeof(nn_canon) / sizeof(nn_canon[0]) == NN_PATTERNS ? 1 : -1];

static const int step_row[4] = {0, 1, 1, 1};
static const int step_col[4] = {1, 0, 1, -1};

/* Compact pattern id per raw index; -1 for patterns that cannot occur. */
static int16_t pattern_id[NN_RAW_COUNT];
static int pattern_ready, pattern_distinct, pattern_missing;

static int offset(int row, int col) { return row * GOMOKU_MAX_SIZE + col; }

static int digit(int raw, int index) { return (raw >> (2 * index)) & 3; }

static int mirrored(int raw)
{
    int index, result = 0;
    for (index = 0; index < NN_SPAN; ++index)
        result |= digit(raw, index) << (2 * (NN_SPAN - 1 - index));
    return result;
}

/* The centre is on the board and off-board cells form a run at either end. */
static int pattern_valid(int raw)
{
    int index, seen = 0;
    if (digit(raw, NN_HALF) == NN_OFF_BOARD) return 0;
    for (index = 0; index < NN_HALF; ++index) {
        if (digit(raw, index) != NN_OFF_BOARD) seen = 1;
        else if (seen) return 0;
    }
    for (seen = 0, index = NN_SPAN - 1; index > NN_HALF; --index) {
        if (digit(raw, index) != NN_OFF_BOARD) seen = 1;
        else if (seen) return 0;
    }
    return 1;
}

static int canon_rank(int canon)
{
    int low = 0, high = NN_PATTERNS - 1;
    while (low <= high) {
        int middle = (low + high) / 2;
        if (nn_canon[middle] == canon) return middle;
        if (nn_canon[middle] < canon) low = middle + 1;
        else high = middle - 1;
    }
    return -1;
}

static void build_patterns(void)
{
    int raw;
    if (pattern_ready) return;
    for (raw = 0; raw < NN_RAW_COUNT; ++raw) {
        int other, rank;
        pattern_id[raw] = -1;
        if (!pattern_valid(raw)) continue;
        other = mirrored(raw);
        rank = canon_rank(raw < other ? raw : other);
        if (rank < 0) { ++pattern_missing; continue; }
        pattern_id[raw] = (int16_t)rank;
        if (raw <= other) ++pattern_distinct;
    }
    pattern_ready = 1;
}

int nn_self_check(void)
{
    int index;
    build_patterns();
    for (index = 1; index < NN_PATTERNS; ++index)
        if (nn_canon[index - 1] >= nn_canon[index]) return 0;
    return !pattern_missing && pattern_distinct == NN_PATTERNS;
}

static int cell_state(const Board *board, int row, int col)
{
    if (row < 0 || col < 0 || row >= board->size || col >= board->size) return NN_OFF_BOARD;
    return (int)board->cells[row][col];
}

void nn_init(NnState *state, const Board *board)
{
    int row, col, direction, index, k;
    build_patterns();
    for (k = 0; k < NN_DIM; ++k) state->acc[k] = 0;
    for (row = 0; row < board->size; ++row)
        for (col = 0; col < board->size; ++col)
            for (direction = 0; direction < 4; ++direction) {
                const int16_t *feature;
                int raw = 0;
                for (index = 0; index < NN_SPAN; ++index)
                    raw |= cell_state(board, row + (index - NN_HALF) * step_row[direction],
                                      col + (index - NN_HALF) * step_col[direction]) << (2 * index);
                state->raw[offset(row, col)][direction] = raw;
                feature = nn_F[pattern_id[raw]];
                for (k = 0; k < NN_DIM; ++k) state->acc[k] += feature[k];
            }
}

void nn_update(NnState *state, const Board *board, Move move)
{
    int direction, distance, k, stone = (int)board->cells[move.row][move.col];
    for (direction = 0; direction < 4; ++direction)
        for (distance = -NN_HALF; distance <= NN_HALF; ++distance) {
            int row = move.row + distance * step_row[direction];
            int col = move.col + distance * step_col[direction];
            int shift = 2 * (NN_HALF - distance), before, after;
            const int16_t *removed, *added;
            if (row < 0 || col < 0 || row >= board->size || col >= board->size) continue;
            before = state->raw[offset(row, col)][direction];
            after = (before & ~(3 << shift)) | (stone << shift);
            if (after == before) continue;
            state->raw[offset(row, col)][direction] = after;
            removed = nn_F[pattern_id[before]];
            added = nn_F[pattern_id[after]];
            for (k = 0; k < NN_DIM; ++k) state->acc[k] += added[k] - removed[k];
        }
}

static void dense(const int8_t weight[NN_DIM][NN_DIM], const int32_t *bias, const int32_t *input, int32_t *output)
{
    int j, k;
    for (j = 0; j < NN_DIM; ++j) {
        int32_t total = bias[j];
        for (k = 0; k < NN_DIM; ++k) total += weight[j][k] * input[k];
        output[j] = total <= 0 ? 0 : total >= 128 * 64 ? 127 : total / 64;
    }
}

int nn_output(const NnState *state, Stone side)
{
    int32_t x0[NN_DIM], x1[NN_DIM], x2[NN_DIM], out;
    int k, s = side == STONE_WHITE;
    for (k = 0; k < NN_DIM; ++k) {
        int32_t value = state->acc[k];
        x0[k] = value <= 0 ? 0 : value >= 128 * 256 ? 127 : value / 256;
    }
    dense(nn_W1[s], nn_B1[s], x0, x1);
    dense(nn_W2[s], nn_B2[s], x1, x2);
    out = nn_B3[s];
    for (k = 0; k < NN_DIM; ++k) out += nn_W3[s][k] * x2[k];
    return out;
}

int nn_evaluate(const NnState *state, Stone side)
{
    int score = nn_output(state, side) / 8;
    return score > NN_SCORE_LIMIT ? NN_SCORE_LIMIT : score < -NN_SCORE_LIMIT ? -NN_SCORE_LIMIT : score;
}

int nn_policy(const NnState *state, Move move, Stone side)
{
    const int32_t *raw = state->raw[offset(move.row, move.col)];
    const int16_t *table = nn_P[side == STONE_WHITE];
    return table[pattern_id[raw[0]]] + table[pattern_id[raw[1]]] +
           table[pattern_id[raw[2]]] + table[pattern_id[raw[3]]];
}
