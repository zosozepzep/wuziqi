#include "position.h"
#include <string.h>

static uint64_t mix(uint64_t value)
{
    value += UINT64_C(0x9e3779b97f4a7c15);
    value = (value ^ (value >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    value = (value ^ (value >> 27)) * UINT64_C(0x94d049bb133111eb);
    return value ^ (value >> 31);
}

static int offset(Move move) { return move.row * GOMOKU_MAX_SIZE + move.col; }
static uint64_t stone_key(Move move, Stone side)
{
    return mix((uint64_t)offset(move) * UINT64_C(2) + (uint64_t)side + UINT64_C(0x57355a51));
}

uint64_t position_full_hash(const Board *board)
{
    uint64_t hash = mix((uint64_t)board->size);
    int row, col;
    for (row = 0; row < board->size; ++row)
        for (col = 0; col < board->size; ++col) {
            Move move = {row, col};
            Stone side = board_at(board, move);
            if (side != STONE_EMPTY) hash ^= stone_key(move, side);
        }
    return hash;
}

uint64_t position_key(const SearchPosition *position, Stone side)
{
    return position->hash ^ mix(UINT64_C(0xb1ac0000) + (uint64_t)side);
}

uint64_t position_after_move_key(const SearchPosition *position, Move move, Stone moved_side, Stone next_side)
{
    return position->hash ^ stone_key(move, moved_side) ^ mix(UINT64_C(0xb1ac0000) + (uint64_t)next_side);
}

int position_line_index(const Board *board, Move move, int direction)
{
    if (direction == 0) return move.row;
    if (direction == 1) return move.col;
    if (direction == 2) return move.row - move.col + board->size - 1;
    return move.row + move.col;
}

static const int pos_dir[4][2] = {{0, 1}, {1, 0}, {1, 1}, {1, -1}};

static void neighbors_change_narrow(SearchPosition *position, Move move, int delta)
{
    int size = position->board.size;
    int r0 = move.row - 2, r1 = move.row + 2;
    int c0 = move.col - 2, c1 = move.col + 2;
    int r, c;
    if (r0 < 0) r0 = 0;
    if (r1 >= size) r1 = size - 1;
    if (c0 < 0) c0 = 0;
    if (c1 >= size) c1 = size - 1;
    for (r = r0; r <= r1; ++r) {
        unsigned short *row_ptr = position->neighbors + r * GOMOKU_MAX_SIZE;
        for (c = c0; c <= c1; ++c)
            row_ptr[c] = (unsigned short)(row_ptr[c] + delta);
    }
}

static void neighbors_change(SearchPosition *position, Move move, int delta)
{
    int size = position->board.size;
    int r0 = move.row - 2, r1 = move.row + 2;
    int c0 = move.col - 2, c1 = move.col + 2;
    int wr0 = move.row - 3, wr1 = move.row + 3;
    int wc0 = move.col - 3, wc1 = move.col + 3;
    int r, c, d;
    static const int line4_off[8][2] = {
        {0, -4}, {0, 4}, {-4, 0}, {4, 0},
        {-4, -4}, {4, 4}, {-4, 4}, {4, -4}
    };
    if (r0 < 0) r0 = 0;
    if (r1 >= size) r1 = size - 1;
    if (c0 < 0) c0 = 0;
    if (c1 >= size) c1 = size - 1;
    for (r = r0; r <= r1; ++r) {
        unsigned short *row_ptr = position->neighbors + r * GOMOKU_MAX_SIZE;
        for (c = c0; c <= c1; ++c)
            row_ptr[c] = (unsigned short)(row_ptr[c] + delta);
    }
    if (wr0 < 0) wr0 = 0;
    if (wr1 >= size) wr1 = size - 1;
    if (wc0 < 0) wc0 = 0;
    if (wc1 >= size) wc1 = size - 1;
    for (r = wr0; r <= wr1; ++r) {
        unsigned short *row_ptr = position->neighbors_wide + r * GOMOKU_MAX_SIZE;
        for (c = wc0; c <= wc1; ++c)
            row_ptr[c] = (unsigned short)(row_ptr[c] + delta);
    }
    for (d = 0; d < 8; ++d) {
        r = move.row + line4_off[d][0];
        c = move.col + line4_off[d][1];
        if (r >= 0 && r < size && c >= 0 && c < size)
            position->neighbors_wide[r * GOMOKU_MAX_SIZE + c] =
                (unsigned short)(position->neighbors_wide[r * GOMOKU_MAX_SIZE + c] + delta);
    }
}

static int wins_at(SearchPosition *position, Move move, Stone side)
{
    GameResult result;
    if (position->board.cells[move.row][move.col] != STONE_EMPTY) return 0;
    if (position->fast_threats && position->rules->is_winning_move) {
        ++position->stats->fast_win_checks;
        return position->rules->is_winning_move(&position->board, move, side, position->rules->context);
    }
    if (!rules_is_legal(position->rules, &position->board, move, side)) return 0;
    ++position->stats->threat_checks;
    board_place(&position->board, move, side);
    result = rules_after_move(position->rules, &position->board, move);
    board_remove(&position->board, move);
    return result_winner(result) == side;
}

static void update_threat_color(SearchPosition *position, Move move, int color, PositionUndo *undo)
{
    int index = offset(move);
    int value = wins_at(position, move, (Stone)(color + 1));
    int prev = position->wins[color][index];
    if (value != prev) {
        position->win_count[color] += value - prev;
        position->wins[color][index] = (unsigned char)value;
        if (undo) undo->win_changes[undo->win_change_count++] = (unsigned short)((color << 9) | index);
    }
}

static void update_threat(SearchPosition *position, Move move)
{
    update_threat_color(position, move, 0, NULL);
    update_threat_color(position, move, 1, NULL);
}

void position_init(SearchPosition *position, const Board *board, const RuleSet *rules,
                   const EvaluationWeights *weights, int incremental, int fast_threats, SearchResult *stats)
{
    int row, col, direction, index;
    memset(position, 0, sizeof(*position));
    position->board = *board;
    position->rules = rules;
    position->weights = *weights;
    position->incremental = incremental;
    position->fast_threats = fast_threats;
    position->cache_wins = incremental && ((rules->capabilities & RULES_LOCAL_LINES) ||
        (fast_threats && (rules->capabilities & RULES_LOCAL_WIN_POINTS)));
    position->stats = stats;
    position->hash = position_full_hash(board);
    if (!incremental) return;
    for (direction = 0; direction < 4; ++direction)
        for (index = 0; index < (direction < 2 ? board->size : 2 * board->size - 1); ++index) {
            int value = evaluate_line(board, direction, index, weights);
            position->lines[direction][index] = value;
            position->evaluation += value;
            ++stats->line_updates;
        }
    for (row = 0; row < board->size; ++row)
        for (col = 0; col < board->size; ++col) {
            Move move = {row, col};
            Stone side = board_at(board, move);
            if (side != STONE_EMPTY) {
                neighbors_change(position, move, 1);
                position->evaluation += (side == STONE_BLACK ? 1 : -1) * evaluate_center(board, move, weights);
            }
            if (position->cache_wins) update_threat(position, move);
        }
}

static void position_sync_nn(SearchPosition *position)
{
    int i, count = position->nn_pending_count;
    if (!count) return;
    for (i = 0; i < count; ++i)
        nn_update_feat(&position->nn, position->nn_pending[i].move, (int)position->nn_pending[i].stone);
    position->nn_pending_count = 0;
    position->nn.move_count = position->board.move_count;
}

static void position_nn_queue(SearchPosition *position, Move move, Stone stone, Stone prev_stone)
{
    int n = position->nn_pending_count;
    if (n > 0) {
        const PositionNnPending *top = &position->nn_pending[n - 1];
        if (top->move.row == move.row && top->move.col == move.col &&
            top->stone == (unsigned char)prev_stone && top->prev_stone == (unsigned char)stone) {
            position->nn_pending_count = n - 1;
            return;
        }
    }
    if (n >= POSITION_NN_PENDING_MAX) {
        position_sync_nn(position);
        n = 0;
    }
    position->nn_pending[n].move = move;
    position->nn_pending[n].stone = (unsigned char)stone;
    position->nn_pending[n].prev_stone = (unsigned char)prev_stone;
    position->nn_pending_count = n + 1;
}

void position_enable_nn(SearchPosition *position)
{
    position->use_nn = 1;
    position->nn_pending_count = 0;
    nn_init(&position->nn, &position->board);
}

void position_make(SearchPosition *position, Move move, Stone side, PositionUndo *undo)
{
    int direction;
    undo->move = move;
    undo->side = side;
    undo->evaluation = position->evaluation;
    undo->win_change_count = 0;
    if (position->incremental && !position->use_nn) {
        for (direction = 0; direction < 4; ++direction)
            undo->line_scores[direction] = position->lines[direction][position_line_index(&position->board, move, direction)];
    }
    position->board.cells[move.row][move.col] = side;
    ++position->board.move_count;
    position->hash ^= stone_key(move, side);
    if (position->use_nn) {
        nn_update_raw(&position->nn, &position->board, move);
        position_nn_queue(position, move, side, STONE_EMPTY);
    }
    if (!position->incremental) return;
    neighbors_change(position, move, 1);
    if (!position->use_nn) {
        position->evaluation += (side == STONE_BLACK ? 1 : -1) *
            evaluate_center(&position->board, move, &position->weights);
        for (direction = 0; direction < 4; ++direction) {
            int index = position_line_index(&position->board, move, direction);
            int value = evaluate_line(&position->board, direction, index, &position->weights);
            position->evaluation += value - position->lines[direction][index];
            position->lines[direction][index] = value;
            ++position->stats->line_updates;
        }
    }
    if (position->cache_wins) {
        int size = position->board.size;
        int move_idx = offset(move);
        int color = side - 1;
        /* Placed cell is no longer empty: clear any cached win for either color. */
        if (position->wins[0][move_idx]) {
            position->wins[0][move_idx] = 0;
            --position->win_count[0];
            undo->win_changes[undo->win_change_count++] = (unsigned short)move_idx;
        }
        if (position->wins[1][move_idx]) {
            position->wins[1][move_idx] = 0;
            --position->win_count[1];
            undo->win_changes[undo->win_change_count++] = (unsigned short)((1u << 9) | (unsigned)move_idx);
        }
        /* Only empty cells within +-5 along the four lines can change win status for `side`. */
        for (direction = 0; direction < 4; ++direction) {
            int dr = pos_dir[direction][0];
            int dc = pos_dir[direction][1];
            int step;
            for (step = -5; step <= 5; ++step) {
                int r, c;
                Move point;
                if (step == 0) continue;
                r = move.row + step * dr;
                c = move.col + step * dc;
                if (r < 0 || r >= size || c < 0 || c >= size) continue;
                if (position->board.cells[r][c] != STONE_EMPTY) continue;
                point.row = r;
                point.col = c;
                update_threat_color(position, point, color, undo);
            }
        }
    }
}

void position_unmake(SearchPosition *position, const PositionUndo *undo)
{
    int i;
    position->board.cells[undo->move.row][undo->move.col] = STONE_EMPTY;
    --position->board.move_count;
    position->hash ^= stone_key(undo->move, undo->side);
    if (position->use_nn) {
        nn_update_raw(&position->nn, &position->board, undo->move);
        position_nn_queue(position, undo->move, STONE_EMPTY, undo->side);
    }
    if (!position->incremental) return;
    neighbors_change(position, undo->move, -1);
    if (!position->use_nn) {
        int direction;
        position->evaluation = undo->evaluation;
        for (direction = 0; direction < 4; ++direction)
            position->lines[direction][position_line_index(&position->board, undo->move, direction)] = undo->line_scores[direction];
    }
    for (i = (int)undo->win_change_count - 1; i >= 0; --i) {
        unsigned short entry = undo->win_changes[i];
        int color = (int)(entry >> 9);
        int idx = (int)(entry & 511u);
        int prev = position->wins[color][idx] ^ 1;
        position->win_count[color] += prev - position->wins[color][idx];
        position->wins[color][idx] = (unsigned char)prev;
    }
}

void position_make_vcf(SearchPosition *position, Move move, Stone side, PositionUndo *undo)
{
    int direction;
    undo->move = move;
    undo->side = side;
    undo->win_change_count = 0;
    position->board.cells[move.row][move.col] = side;
    ++position->board.move_count;
    position->hash ^= stone_key(move, side);
    if (position->cache_wins) {
        int size = position->board.size;
        int move_idx = offset(move);
        int color = side - 1;
        if (position->wins[0][move_idx]) {
            position->wins[0][move_idx] = 0;
            --position->win_count[0];
            undo->win_changes[undo->win_change_count++] = (unsigned short)move_idx;
        }
        if (position->wins[1][move_idx]) {
            position->wins[1][move_idx] = 0;
            --position->win_count[1];
            undo->win_changes[undo->win_change_count++] = (unsigned short)((1u << 9) | (unsigned)move_idx);
        }
        for (direction = 0; direction < 4; ++direction) {
            int dr = pos_dir[direction][0];
            int dc = pos_dir[direction][1];
            int step;
            for (step = -5; step <= 5; ++step) {
                int r, c;
                Move point;
                if (step == 0) continue;
                r = move.row + step * dr;
                c = move.col + step * dc;
                if (r < 0 || r >= size || c < 0 || c >= size) continue;
                if (position->board.cells[r][c] != STONE_EMPTY) continue;
                point.row = r;
                point.col = c;
                update_threat_color(position, point, color, undo);
            }
        }
    }
}

void position_unmake_vcf(SearchPosition *position, const PositionUndo *undo)
{
    int i;
    position->board.cells[undo->move.row][undo->move.col] = STONE_EMPTY;
    --position->board.move_count;
    position->hash ^= stone_key(undo->move, undo->side);
    for (i = (int)undo->win_change_count - 1; i >= 0; --i) {
        unsigned short entry = undo->win_changes[i];
        int color = (int)(entry >> 9);
        int idx = (int)(entry & 511u);
        int prev = position->wins[color][idx] ^ 1;
        position->win_count[color] += prev - position->wins[color][idx];
        position->wins[color][idx] = (unsigned char)prev;
    }
}

void position_make_vct(SearchPosition *position, Move move, Stone side, PositionUndo *undo)
{
    position_make_vcf(position, move, side, undo);
    if (position->use_nn) nn_update_raw(&position->nn, &position->board, move);
    if (position->incremental) neighbors_change_narrow(position, move, 1);
}

void position_unmake_vct(SearchPosition *position, const PositionUndo *undo)
{
    position_unmake_vcf(position, undo);
    if (position->use_nn) nn_update_raw(&position->nn, &position->board, undo->move);
    if (position->incremental) neighbors_change_narrow(position, undo->move, -1);
}

int position_wins(SearchPosition *position, Stone side, Move *moves)
{
    int row, col, count = 0;
    int size = position->board.size;
    if (position->cache_wins) {
        int remaining = position->win_count[side - 1];
        const unsigned char *table = position->wins[side - 1];
        if (!remaining) return 0;
        for (row = 0; row < size; ++row) {
            const unsigned char *row_ptr = table + row * GOMOKU_MAX_SIZE;
            for (col = 0; col < size; ++col) {
                if (row_ptr[col]) {
                    moves[count].row = row;
                    moves[count].col = col;
                    ++count;
                    if (--remaining == 0) return count;
                }
            }
        }
        return count;
    }
    for (row = 0; row < size; ++row)
        for (col = 0; col < size; ++col) {
            Move move = {row, col};
            if (wins_at(position, move, side))
                moves[count++] = move;
        }
    return count;
}

int position_nearby(const SearchPosition *position, Move move)
{
    int dr, dc;
    if (!position->board.move_count)
        return move.row == position->board.size / 2 && move.col == position->board.size / 2;
    if (position->incremental) return position->neighbors[offset(move)] != 0;
    for (dr = -2; dr <= 2; ++dr)
        for (dc = -2; dc <= 2; ++dc) {
            Move point = {move.row + dr, move.col + dc};
            if (board_contains(&position->board, point) && board_at(&position->board, point) != STONE_EMPTY) return 1;
        }
    return 0;
}

int position_nearby_wide(const SearchPosition *position, Move move)
{
    int dr, dc, d;
    static const int line4_off[8][2] = {
        {0, -4}, {0, 4}, {-4, 0}, {4, 0},
        {-4, -4}, {4, 4}, {-4, 4}, {4, -4}
    };
    if (!position->board.move_count)
        return move.row == position->board.size / 2 && move.col == position->board.size / 2;
    if (position->incremental) return position->neighbors_wide[offset(move)] != 0;
    for (dr = -3; dr <= 3; ++dr)
        for (dc = -3; dc <= 3; ++dc) {
            Move point = {move.row + dr, move.col + dc};
            if (board_contains(&position->board, point) && board_at(&position->board, point) != STONE_EMPTY) return 1;
        }
    for (d = 0; d < 8; ++d) {
        Move point = {move.row + line4_off[d][0], move.col + line4_off[d][1]};
        if (board_contains(&position->board, point) && board_at(&position->board, point) != STONE_EMPTY) return 1;
    }
    return 0;
}

int position_evaluate(SearchPosition *position, Stone side)
{
    int score;
    ++position->stats->eval_calls;
    if (position->use_nn) {
        if (position->nn_pending_count) position_sync_nn(position);
        return nn_evaluate(&position->nn, side);
    }
    if (!position->incremental) return evaluate_position(&position->board, side, &position->weights);
    score = side == STONE_BLACK ? position->evaluation : -position->evaluation;
    return score > 1000000 ? 1000000 : score < -1000000 ? -1000000 : score;
}

int position_move_order(SearchPosition *position, Move move, Stone side)
{
    if (position->use_nn) {
        if (position->nn_pending_count) position_sync_nn(position);
        return nn_policy(&position->nn, move, side);
    }
    return position->window_ordering ?
        evaluate_move_order_windows(&position->board, move, side, &position->weights) :
        evaluate_move_order(&position->board, move, side, &position->weights);
}

int position_move_order_fast(const SearchPosition *position, Move move, Stone side)
{
    if (position->use_nn) return nn_policy_linear(&position->nn, move, side);
    return position->window_ordering ?
        evaluate_move_order_windows(&position->board, move, side, &position->weights) :
        evaluate_move_order(&position->board, move, side, &position->weights);
}
