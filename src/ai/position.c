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

int position_line_index(const Board *board, Move move, int direction)
{
    if (direction == 0) return move.row;
    if (direction == 1) return move.col;
    if (direction == 2) return move.row - move.col + board->size - 1;
    return move.row + move.col;
}

static void neighbors_change(SearchPosition *position, Move move, int delta)
{
    int dr, dc;
    for (dr = -2; dr <= 2; ++dr)
        for (dc = -2; dc <= 2; ++dc) {
            Move point = {move.row + dr, move.col + dc};
            if (board_contains(&position->board, point))
                position->neighbors[offset(point)] = (unsigned short)(position->neighbors[offset(point)] + delta);
        }
}

static int wins_at(SearchPosition *position, Move move, Stone side)
{
    GameResult result;
    if (board_at(&position->board, move) != STONE_EMPTY) return 0;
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

static void update_threat(SearchPosition *position, Move move)
{
    int color, index = offset(move);
    for (color = 0; color < 2; ++color) {
        int value = wins_at(position, move, (Stone)(color + 1));
        position->win_count[color] += value - position->wins[color][index];
        position->wins[color][index] = (unsigned char)value;
    }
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

void position_enable_nn(SearchPosition *position)
{
    position->use_nn = 1;
    nn_init(&position->nn, &position->board);
}

void position_make(SearchPosition *position, Move move, Stone side, PositionUndo *undo)
{
    int direction, row, col;
    undo->move = move;
    undo->side = side;
    undo->evaluation = position->evaluation;
    if (position->incremental) {
        memcpy(undo->wins, position->wins, sizeof(undo->wins));
        memcpy(undo->win_count, position->win_count, sizeof(undo->win_count));
        for (direction = 0; direction < 4; ++direction)
            undo->line_scores[direction] = position->lines[direction][position_line_index(&position->board, move, direction)];
    }
    board_place(&position->board, move, side);
    position->hash ^= stone_key(move, side);
    if (position->use_nn) nn_update(&position->nn, &position->board, move);
    if (!position->incremental) return;
    neighbors_change(position, move, 1);
    if (!position->use_nn) position->evaluation += (side == STONE_BLACK ? 1 : -1) *
        evaluate_center(&position->board, move, &position->weights);
    for (direction = 0; !position->use_nn && direction < 4; ++direction) {
        int index = position_line_index(&position->board, move, direction);
        int value = evaluate_line(&position->board, direction, index, &position->weights);
        position->evaluation += value - position->lines[direction][index];
        position->lines[direction][index] = value;
        ++position->stats->line_updates;
    }
    if (position->cache_wins)
        for (row = 0; row < position->board.size; ++row)
            for (col = 0; col < position->board.size; ++col)
                if (row == move.row || col == move.col || row - col == move.row - move.col || row + col == move.row + move.col) {
                    Move point = {row, col};
                    update_threat(position, point);
                }
}

void position_unmake(SearchPosition *position, const PositionUndo *undo)
{
    int direction;
    board_remove(&position->board, undo->move);
    position->hash ^= stone_key(undo->move, undo->side);
    if (position->use_nn) nn_update(&position->nn, &position->board, undo->move);
    if (!position->incremental) return;
    neighbors_change(position, undo->move, -1);
    position->evaluation = undo->evaluation;
    memcpy(position->wins, undo->wins, sizeof(undo->wins));
    memcpy(position->win_count, undo->win_count, sizeof(undo->win_count));
    for (direction = 0; direction < 4; ++direction)
        position->lines[direction][position_line_index(&position->board, undo->move, direction)] = undo->line_scores[direction];
}

int position_wins(SearchPosition *position, Stone side, Move *moves)
{
    int row, col, count = 0;
    int cached = position->cache_wins;
    for (row = 0; row < position->board.size; ++row)
        for (col = 0; col < position->board.size; ++col) {
            Move move = {row, col};
            if (cached ? position->wins[side - 1][offset(move)] : wins_at(position, move, side))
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

int position_evaluate(SearchPosition *position, Stone side)
{
    int score;
    ++position->stats->eval_calls;
    if (position->use_nn) return nn_evaluate(&position->nn, side);
    if (!position->incremental) return evaluate_position(&position->board, side, &position->weights);
    score = side == STONE_BLACK ? position->evaluation : -position->evaluation;
    return score > 1000000 ? 1000000 : score < -1000000 ? -1000000 : score;
}

int position_move_order(const SearchPosition *position, Move move, Stone side)
{
    if (position->use_nn) return nn_policy(&position->nn, move, side);
    return position->window_ordering ?
        evaluate_move_order_windows(&position->board, move, side, &position->weights) :
        evaluate_move_order(&position->board, move, side, &position->weights);
}
