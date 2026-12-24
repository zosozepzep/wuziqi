#include "gomoku/renju_rules.h"

/* 标准连珠禁手规则（renju）实现：
 * 包含黑棋长连、双四、三三禁手，五连优先，以及基于棋子集合去重与递归校验的假活三排除。
 * 统计四和三时按构成棋子的位掩码集合去重，而不是按方向计数，以正确处理同方向双四
 * 和单个活四两端重复计数的问题。 */
static const int directions[4][2] = {{0, 1}, {1, 0}, {1, 1}, {1, -1}};

#define RENJU_OUT 3

/* 统计落点沿指定方向连续同色棋子总数 */
static int line_length(const Board *board, Move origin, int direction)
{
    int size = board->size;
    int dr = directions[direction][0], dc = directions[direction][1];
    Stone side = board->cells[origin.row][origin.col];
    int count = 1, r, c;
    for (r = origin.row - dr, c = origin.col - dc;
         r >= 0 && r < size && c >= 0 && c < size && board->cells[r][c] == side;
         r -= dr, c -= dc) ++count;
    for (r = origin.row + dr, c = origin.col + dc;
         r >= 0 && r < size && c >= 0 && c < size && board->cells[r][c] == side;
         r += dr, c += dc) ++count;
    return count;
}

/* 检查落子后是否立即成五（黑棋须恰好五子，白棋五子或以上均胜） */
static GameResult line_result(const Board *board, Move move)
{
    Stone side = board->cells[move.row][move.col];
    int d;
    if (side == STONE_EMPTY) return GAME_ONGOING;
    for (d = 0; d < 4; ++d) {
        int length = line_length(board, move, d);
        if ((side == STONE_BLACK && length == 5) || (side == STONE_WHITE && length >= 5))
            return side == STONE_BLACK ? GAME_BLACK_WIN : GAME_WHITE_WIN;
    }
    return GAME_ONGOING;
}

/* 潜在活三描述：记录补成活四的空位坐标、棋子集合掩码及所在方向 */
typedef struct { Move extension; unsigned mask; int direction; } Three;

static int same_three(Three a, Three b)
{
    return a.direction == b.direction && a.mask == b.mask;
}

/* 沿方向 d 抽取以 move 为中心（下标 5 视为黑子）的长度 11 格窗口，
 * 返回距中心 [-4, +4] 范围内已有黑子数量（不含中心本身）。 */
static int read_black_line11(const Board *board, Move move, int d, unsigned char line[11])
{
    int size = board->size;
    int dr = directions[d][0], dc = directions[d][1];
    int r = move.row - 5 * dr, c = move.col - 5 * dc;
    int i, near_black = 0;
    for (i = 0; i < 11; ++i, r += dr, c += dc) {
        if (i == 5) {
            line[5] = STONE_BLACK;
        } else if (r >= 0 && r < size && c >= 0 && c < size) {
            unsigned char cell = (unsigned char)board->cells[r][c];
            line[i] = cell;
            if (cell == STONE_BLACK && i >= 1 && i <= 9) ++near_black;
        } else {
            line[i] = RENJU_OUT;
        }
    }
    return near_black;
}

/* 计算 11 格窗口中穿过中心点的连续黑子长度 */
static int run_length_line11(const unsigned char line[11])
{
    int count = 1, i;
    for (i = 4; i >= 0 && line[i] == STONE_BLACK; --i) ++count;
    for (i = 6; i < 11 && line[i] == STONE_BLACK; ++i) ++count;
    return count;
}

/* 在 11 格窗口内枚举所有含中心点的 5 格窗口，识别可补成恰好五子的“四”，
 * 并按四枚黑子的位掩码去重，防止单个活四的两端被重复计数。 */
static int fours_in_line11(const unsigned char line[11])
{
    unsigned seen[5];
    int count = 0, start;
    for (start = 1; start <= 5; ++start) {
        int offset, stones = 0, empty = 0, i;
        unsigned mask = 0;
        for (offset = start; offset < start + 5; ++offset) {
            unsigned char cell = line[offset];
            if (cell == STONE_BLACK) {
                ++stones;
                mask |= 1u << (unsigned)(offset - 1);
            } else if (cell == STONE_EMPTY) {
                ++empty;
            }
        }
        if (stones != 4 || empty != 1) continue;
        if (line[start - 1] == STONE_BLACK || line[start + 5] == STONE_BLACK) continue;
        for (i = 0; i < count && seen[i] != mask; ++i) {}
        if (i == count) seen[count++] = mask;
    }
    return count;
}

/* 在 11 格窗口内枚举所有含中心点的 4 格窗口，寻找可补成活四的潜在活三并记录补四点 */
static int possible_threes_in_line11(const unsigned char line[11], Move move, int d, Three *threes, int count)
{
    int start;
    int dr = directions[d][0], dc = directions[d][1];
    for (start = 2; start <= 5; ++start) {
        int offset, stones = 0, empty = 0;
        Three three = { { -1, -1 }, 0, d };
        if (line[start - 1] != STONE_EMPTY || line[start + 4] != STONE_EMPTY ||
            line[start - 2] == STONE_BLACK || line[start + 5] == STONE_BLACK) continue;
        for (offset = start; offset < start + 4; ++offset) {
            unsigned char cell = line[offset];
            if (cell == STONE_BLACK) {
                ++stones;
                three.mask |= 1u << (unsigned)(offset - 2);
            } else if (cell == STONE_EMPTY) {
                ++empty;
                three.extension.row = move.row + (offset - 5) * dr;
                three.extension.col = move.col + (offset - 5) * dc;
            }
        }
        if (stones == 3 && empty == 1) threes[count++] = three;
    }
    return count;
}

/* 只读禁手判定入口：不修改调用方棋盘，仅在需要递归校验假活三时才拷贝局部副本 */
static RenjuFoul classify_readonly(const Board *board, Move move, int placed);

/* 在可修改的私有棋盘副本上递归判定黑棋禁手（五连优先 -> 长连 -> 双四 -> 递归真活三） */
static RenjuFoul classify_mutable(Board *board, Move move)
{
    unsigned char lines[4][11];
    int near_b[4], run[4];
    int d, active_dirs = 0, max_b = 0, four_count = 0, count = 0, i, j, possible = 0, real = 0;
    Three threes[16];

    for (d = 0; d < 4; ++d) {
        near_b[d] = read_black_line11(board, move, d, lines[d]);
        run[d] = run_length_line11(lines[d]);
        if (run[d] == 5) return RENJU_NO_FOUL;
        if (near_b[d] >= 2) {
            ++active_dirs;
            if (near_b[d] > max_b) max_b = near_b[d];
        }
    }
    for (d = 0; d < 4; ++d)
        if (run[d] > 5) return RENJU_OVERLINE;
    /* 若既没有至少两个方向各有 >=2 枚邻近黑子，也没有单方向 >=3 枚黑子，则不可能形成双四或双三 */
    if (!active_dirs || (active_dirs == 1 && max_b < 3)) return RENJU_NO_FOUL;
    for (d = 0; d < 4; ++d) {
        if (near_b[d] < 3) continue;
        four_count += fours_in_line11(lines[d]);
        if (four_count >= 2) return RENJU_DOUBLE_FOUR;
    }
    for (d = 0; d < 4; ++d) {
        if (near_b[d] < 2) continue;
        count = possible_threes_in_line11(lines[d], move, d, threes, count);
    }
    for (i = 0; i < count; ++i) {
        for (j = 0; j < i && !same_three(threes[i], threes[j]); ++j) {}
        possible += j == i;
    }
    if (possible < 2) return RENJU_NO_FOUL;
    for (i = 0; i < count; ++i) {
        RenjuFoul foul;
        if (!threes[i].mask) continue;
        board->cells[threes[i].extension.row][threes[i].extension.col] = STONE_BLACK;
        ++board->move_count;
        foul = classify_mutable(board, threes[i].extension);
        board->cells[threes[i].extension.row][threes[i].extension.col] = STONE_EMPTY;
        --board->move_count;
        if (foul != RENJU_NO_FOUL) continue;
        if (++real >= 2) return RENJU_DOUBLE_THREE;
        for (j = i + 1; j < count; ++j)
            if (same_three(threes[i], threes[j])) threes[j].mask = 0;
    }
    return RENJU_NO_FOUL;
}

/* 只读禁手判定入口：不修改调用方棋盘，仅在需要递归校验假活三时才拷贝局部副本 */
static RenjuFoul classify_readonly(const Board *board, Move move, int placed)
{
    unsigned char lines[4][11];
    int near_b[4], run[4];
    int d, active_dirs = 0, max_b = 0, four_count = 0, count = 0, i, j, possible = 0, real = 0;
    Three threes[16];
    Board copy;

    for (d = 0; d < 4; ++d) {
        near_b[d] = read_black_line11(board, move, d, lines[d]);
        run[d] = run_length_line11(lines[d]);
        if (run[d] == 5) return RENJU_NO_FOUL;
        if (near_b[d] >= 2) {
            ++active_dirs;
            if (near_b[d] > max_b) max_b = near_b[d];
        }
    }
    for (d = 0; d < 4; ++d)
        if (run[d] > 5) return RENJU_OVERLINE;
    if (!active_dirs || (active_dirs == 1 && max_b < 3)) return RENJU_NO_FOUL;
    for (d = 0; d < 4; ++d) {
        if (near_b[d] < 3) continue;
        four_count += fours_in_line11(lines[d]);
        if (four_count >= 2) return RENJU_DOUBLE_FOUR;
    }
    for (d = 0; d < 4; ++d) {
        if (near_b[d] < 2) continue;
        count = possible_threes_in_line11(lines[d], move, d, threes, count);
    }
    for (i = 0; i < count; ++i) {
        for (j = 0; j < i && !same_three(threes[i], threes[j]); ++j) {}
        possible += j == i;
    }
    if (possible < 2) return RENJU_NO_FOUL;
    /* 仅当去重后的潜在活三数不少于 2 时才复制棋盘进行递归校验 */
    copy = *board;
    if (!placed) {
        copy.cells[move.row][move.col] = STONE_BLACK;
        ++copy.move_count;
    }
    for (i = 0; i < count; ++i) {
        RenjuFoul foul;
        if (!threes[i].mask) continue;
        copy.cells[threes[i].extension.row][threes[i].extension.col] = STONE_BLACK;
        ++copy.move_count;
        foul = classify_mutable(&copy, threes[i].extension);
        copy.cells[threes[i].extension.row][threes[i].extension.col] = STONE_EMPTY;
        --copy.move_count;
        if (foul != RENJU_NO_FOUL) continue;
        if (++real >= 2) return RENJU_DOUBLE_THREE;
        for (j = i + 1; j < count; ++j)
            if (same_three(threes[i], threes[j])) threes[j].mask = 0;
    }
    return RENJU_NO_FOUL;
}

/* 对外接口：判定已落盘黑棋是否触发禁手 */
RenjuFoul renju_foul_after_move(const Board *board, Move move)
{
    if (!board || board_at(board, move) != STONE_BLACK) return RENJU_NO_FOUL;
    return classify_readonly(board, move, 1);
}

/* 判断某空位是否满足基础落盘与开局区域约束（不排除黑棋禁手） */
static int playable(const Board *board, Move move, Stone side, const void *context)
{
    const RenjuRuleConfig *config = (const RenjuRuleConfig *)context;
    int center = board->size / 2;
    if (move.row < 0 || move.col < 0 || move.row >= board->size || move.col >= board->size ||
        board->cells[move.row][move.col] != STONE_EMPTY || stone_other(side) == STONE_EMPTY) return 0;
    if (config->center_first && board->move_count == 0 &&
        (side != STONE_BLACK || move.row != center || move.col != center)) return 0;
    if (board->move_count == 1 && side == STONE_WHITE) {
        if (config->white_opening == WHITE_OPEN_UPPER && move.row <= center) return 0;
        if (config->white_opening == WHITE_OPEN_LOWER && move.row >= center) return 0;
    }
    return 1;
}

/* 完整合法性校验：白棋满足 playable 即可，黑棋额外要求非禁手 */
static int legal(const Board *board, Move move, Stone side, const void *context)
{
    if (!playable(board, move, side, context)) return 0;
    if (side == STONE_WHITE) return 1;
    return classify_readonly(board, move, 0) == RENJU_NO_FOUL;
}

/* 精确快速一步判胜回调：因五连优先于禁手，无需为非胜点执行递归禁手校验 */
static int is_winning_move(const Board *board, Move move, Stone side, const void *context)
{
    int d, size = board->size;
    if (!playable(board, move, side, context)) return 0;
    for (d = 0; d < 4; ++d) {
        int dr = directions[d][0], dc = directions[d][1];
        int count = 1, r, c;
        for (r = move.row - dr, c = move.col - dc;
             r >= 0 && r < size && c >= 0 && c < size && board->cells[r][c] == side;
             r -= dr, c -= dc) ++count;
        for (r = move.row + dr, c = move.col + dc;
             r >= 0 && r < size && c >= 0 && c < size && board->cells[r][c] == side;
             r += dr, c += dc) ++count;
        /* 恰好五连优先于黑棋一切禁手；白棋五连或长连均直接获胜 */
        if (count == 5 || (side == STONE_WHITE && count > 5)) return 1;
    }
    return 0;
}

/* 冲四威胁必要条件过滤：检查落子后是否在某 5 格窗口内形成四己一空，用于快速裁剪 VCF 候选 */
static int may_create_threat(const Board *board, Move move, Stone side, const void *context)
{
    int d, size = board->size;
    (void)context;
    if (move.row < 0 || move.col < 0 || move.row >= size || move.col >= size ||
        board->cells[move.row][move.col] != STONE_EMPTY) return 0;
    /* 若能制造新的一步胜点，该落点必包含在某个含 3 枚原有己方子与 1 枚空位的五格窗口中；
     * 过滤后保留的候选仍须经由完整规则校验禁手与胜负。 */
    for (d = 0; d < 4; ++d) {
        int dr = directions[d][0], dc = directions[d][1];
        unsigned char line[11];
        int i, start, near_side = 0;
        int r = move.row - 5 * dr, c = move.col - 5 * dc;
        for (i = 0; i < 11; ++i, r += dr, c += dc) {
            if (i == 5) {
                line[5] = (unsigned char)side;
            } else if (r >= 0 && r < size && c >= 0 && c < size) {
                unsigned char cell = (unsigned char)board->cells[r][c];
                line[i] = cell;
                if (cell == (unsigned char)side && i >= 1 && i <= 9) ++near_side;
            } else {
                line[i] = RENJU_OUT;
            }
        }
        if (near_side < 3) continue;
        for (start = 1; start <= 5; ++start) {
            int offset, stones = 0, empty = 0;
            for (offset = start; offset < start + 5; ++offset) {
                if (line[offset] == (unsigned char)side) ++stones;
                else if (line[offset] == STONE_EMPTY) ++empty;
            }
            if (stones != 4 || empty != 1) continue;
            if (side == STONE_BLACK && (line[start - 1] == STONE_BLACK || line[start + 5] == STONE_BLACK)) continue;
            return 1;
        }
    }
    return 0;
}

/* 满盘时的胜负裁定：默认计白方胜，plain_draw 为 1 时计和棋 */
static GameResult full_board_result(const void *context)
{
    return ((const RenjuRuleConfig *)context)->plain_draw ? GAME_DRAW : GAME_WHITE_WIN;
}

/* 落子后裁决：先判连五，再判黑棋禁手，最后判满盘 */
static GameResult after_move(const Board *board, Move move, const void *context)
{
    GameResult result = line_result(board, move);
    if (result != GAME_ONGOING) return result;
    if (renju_foul_after_move(board, move) != RENJU_NO_FOUL) return GAME_WHITE_WIN;
    return board_is_full(board) ? full_board_result(context) : GAME_ONGOING;
}

/* 导入无历史棋盘的胜负检查：仅扫描已完成胜线，避免将旧棋子误判为禁手 */
static GameResult position_result(const Board *board, const void *context)
{
    int row, col;
    for (row = 0; row < board->size; ++row)
        for (col = 0; col < board->size; ++col) {
            Move move = {row, col};
            GameResult result = line_result(board, move);
            if (result != GAME_ONGOING) return result;
        }
    return board_is_full(board) ? full_board_result(context) : GAME_ONGOING;
}

/* 无合法着法时的结果：若棋盘未满则黑方被迫走禁手判负 */
static GameResult no_moves_result(const Board *board, Stone side, const void *context)
{
    if (board_is_full(board)) return full_board_result(context);
    return side == STONE_BLACK ? GAME_WHITE_WIN : GAME_BLACK_WIN;
}

/* 构造标准连珠规则集（renju）：因五连优先，支持一步胜点稳定与局部一步判胜加速，但不启用 RULES_LOCAL_LINES */
RuleSet rules_renju(const RenjuRuleConfig *config)
{
    static const RenjuRuleConfig defaults = {1, WHITE_OPEN_ANY, 0};
    RuleSet rules = {"renju", legal, after_move, 0, RULES_STABLE_WIN_POINTS | RULES_LOCAL_WIN_POINTS,
                     playable, position_result, no_moves_result, is_winning_move, may_create_threat};
    rules.context = config ? config : &defaults;
    return rules;
}
