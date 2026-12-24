/* 搜索局面增量状态管理：维护 Zobrist 哈希、5x5 邻域、局部一步胜点缓存与延迟 NN 同步。 */
#include "position.h"
#include <string.h>

/* SplitMix64 哈希混淆函数，为棋盘尺寸、落点与执棋方生成均匀分布的 64 位键值 */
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

/* 计算整盘棋面的完整 Zobrist 哈希（不含当前执棋方） */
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

/* 返回包含执棋方信息的局面置换表键值 */
uint64_t position_key(const SearchPosition *position, Stone side)
{
    return position->hash ^ mix(UINT64_C(0xb1ac0000) + (uint64_t)side);
}

/* 以 O(1) 复杂度推算落子后的局面哈希键，无需实际修改棋盘 */
uint64_t position_after_move_key(const SearchPosition *position, Move move, Stone moved_side, Stone next_side)
{
    return position->hash ^ stone_key(move, moved_side) ^ mix(UINT64_C(0xb1ac0000) + (uint64_t)next_side);
}

/* 计算格点沿指定方向（横、竖、主斜、副斜）对应的直线编号 */
int position_line_index(const Board *board, Move move, int direction)
{
    if (direction == 0) return move.row;
    if (direction == 1) return move.col;
    if (direction == 2) return move.row - move.col + board->size - 1;
    return move.row + move.col;
}

static const int pos_dir[4][2] = {{0, 1}, {1, 0}, {1, 1}, {1, -1}};

/* 更新落点周围 5x5 邻域（切比雪夫距离 <= 2）的相邻棋子计数 */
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
    neighbors_change_narrow(position, move, delta);
}

/* 查询指定空位是否为 side 的合法一步胜点（优先走规则提供的快速胜点回调） */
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

/* 更新单个空位对指定颜色的一步胜缓存；启用 NN 时先用 O(1) 标志位预筛，跳过非成五点 */
static void update_threat_color(SearchPosition *position, Move move, int color, PositionUndo *undo, int use_nn_filter)
{
    int index = offset(move);
    int prev = position->wins[color][index];
    int value;
    if (use_nn_filter) {
        unsigned win_bit = color == 0 ? NN_FLAG_BLACK_WIN : NN_FLAG_WHITE_WIN;
        if (!(nn_cell_flags(&position->nn, move) & win_bit)) {
            if (prev) {
                --position->win_count[color];
                position->wins[color][index] = 0;
                if (undo) undo->win_changes[undo->win_change_count++] = (unsigned short)((color << 9) | index);
            }
            return;
        }
    }
    value = wins_at(position, move, (Stone)(color + 1));
    if (value != prev) {
        position->win_count[color] += value - prev;
        position->wins[color][index] = (unsigned char)value;
        if (undo) undo->win_changes[undo->win_change_count++] = (unsigned short)((color << 9) | index);
    }
}

static void update_threat(SearchPosition *position, Move move)
{
    update_threat_color(position, move, 0, NULL, 0);
    update_threat_color(position, move, 1, NULL, 0);
}

/* 落子后仅更新落点本身与四条直线上距其 +-5 格内的空位一步胜状态，并记录变更以便回溯 */
static void update_wins_after_place(SearchPosition *position, Move move, Stone side,
                                    PositionUndo *undo, int use_nn_filter)
{
    int size = position->board.size;
    int move_idx = offset(move);
    int color = side - 1;
    int direction;
    /* 刚落子的格点不再为空，清除其原有的黑白一步胜缓存 */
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
    /* 仅有四条直线 +-5 格内的空位可能因本次落子改变该方的一步胜状态 */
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
            update_threat_color(position, point, color, undo, use_nn_filter);
        }
    }
}

/* 初始化搜索局面：拷贝棋盘、计算初始哈希，并按增量开关预填充直线分、邻域与胜点缓存 */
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

/* 将延迟队列中积累的落子/提子操作按序刷入 192 维神经网络特征累加器 */
static void position_sync_nn(SearchPosition *position)
{
    int i, count = position->nn_pending_count;
    if (!count) return;
    for (i = 0; i < count; ++i)
        nn_update_feat(&position->nn, position->nn_pending[i].move, (int)position->nn_pending[i].stone);
    position->nn_pending_count = 0;
    position->nn.move_count = position->board.move_count;
}

/* 将单步棋子变化压入延迟 NN 队列；若与栈顶互为逆操作则 O(1) 直接抵消，免除无效特征计算 */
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

/* 启用内置量化神经网络并初始化全盘特征状态 */
void position_enable_nn(SearchPosition *position)
{
    position->use_nn = 1;
    position->nn_pending_count = 0;
    nn_init(&position->nn, &position->board);
}

/* 常规搜索落子：更新棋盘、哈希、原始线型编码、延迟 NN 队列、邻域、经典直线分及一步胜缓存 */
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
    if (position->cache_wins) update_wins_after_place(position, move, side, undo, position->use_nn);
}

/* 常规搜索撤销：按逆序无损恢复棋盘、哈希、延迟 NN 队列、邻域及一步胜缓存 */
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

/* 轻量 VCF 专用落子与撤销（仅维护棋盘、哈希与一步胜缓存） */
void position_make_vcf(SearchPosition *position, Move move, Stone side, PositionUndo *undo)
{
    undo->move = move;
    undo->side = side;
    undo->win_change_count = 0;
    position->board.cells[move.row][move.col] = side;
    ++position->board.move_count;
    position->hash ^= stone_key(move, side);
    if (position->cache_wins) update_wins_after_place(position, move, side, undo, 0);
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

/* VCT 专用快速落子与撤销（同步维护原始线型编码与 5x5 邻域，跳过高维特征累加） */
void position_make_vct(SearchPosition *position, Move move, Stone side, PositionUndo *undo)
{
    undo->move = move;
    undo->side = side;
    undo->win_change_count = 0;
    position->board.cells[move.row][move.col] = side;
    ++position->board.move_count;
    position->hash ^= stone_key(move, side);
    if (position->use_nn) nn_update_raw(&position->nn, &position->board, move);
    if (position->cache_wins) update_wins_after_place(position, move, side, undo, position->use_nn);
    if (position->incremental) neighbors_change_narrow(position, move, 1);
}

void position_unmake_vct(SearchPosition *position, const PositionUndo *undo)
{
    position_unmake_vcf(position, undo);
    if (position->use_nn) nn_update_raw(&position->nn, &position->board, undo->move);
    if (position->incremental) neighbors_change_narrow(position, undo->move, -1);
}

/* 枚举指定方全部一步胜点：启用胜点缓存时直接按计数提前结束扫描 */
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

/* 判断空位是否位于任意已有棋子的 5x5 邻域内（空盘时仅返回天元） */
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

/* 根节点扩展邻域判断：覆盖 7x7 范围及四方向距棋子 4 格内的潜在连线点 */
int position_nearby_wide(const SearchPosition *position, Move move)
{
    int dr, dc, d;
    static const int line4_off[8][2] = {
        {0, -4}, {0, 4}, {-4, 0}, {4, 0},
        {-4, -4}, {4, 4}, {-4, 4}, {4, -4}
    };
    if (!position->board.move_count)
        return move.row == position->board.size / 2 && move.col == position->board.size / 2;
    if (position->incremental && position->neighbors[offset(move)] != 0) return 1;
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

/* 计算当前局面的静态评估分：使用 NN 时先按需刷入延迟队列，再执行神经网络前向推理 */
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

/* 计算候选着法的静态排序分（NN 模式触发延迟同步并调用含空间卷积的策略头） */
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

/* 供 VCT/VCF 使用的轻量静态排序分（NN 模式仅查线性先验表，不触发特征累加同步） */
int position_move_order_fast(const SearchPosition *position, Move move, Stone side)
{
    if (position->use_nn) return nn_policy_linear(&position->nn, move, side);
    return position->window_ordering ?
        evaluate_move_order_windows(&position->board, move, side, &position->weights) :
        evaluate_move_order(&position->board, move, side, &position->weights);
}
