/* 抽象规则接口的公共检查与包装实现。 */
#include "gomoku/rules.h"

/* 校验规则对象是否具备必需的核心回调 */
int rules_valid(const RuleSet *rules)
{
    return rules && rules->is_legal && rules->result_after_move;
}

/* 完整合法性校验（供 AI 候选生成与规则判定使用，排除禁手点） */
int rules_is_legal(const RuleSet *rules, const Board *board, Move move, Stone side)
{
    return rules_valid(rules) && board_contains(board, move) &&
           stone_other(side) != STONE_EMPTY && board_at(board, move) == STONE_EMPTY &&
           rules->is_legal(board, move, side, rules->context);
}

/* 落子后的胜负或禁手结果裁定 */
GameResult rules_after_move(const RuleSet *rules, const Board *board, Move move)
{
    return rules->result_after_move(board, move, rules->context);
}

/* 校验人工或协议输入是否可落盘（规则支持时允许黑方落入禁手以即时判负） */
int rules_is_playable(const RuleSet *rules, const Board *board, Move move, Stone side)
{
    if (!rules_valid(rules) || !board_contains(board, move) ||
        stone_other(side) == STONE_EMPTY || board_at(board, move) != STONE_EMPTY) return 0;
    return rules->is_playable ? rules->is_playable(board, move, side, rules->context) :
                               rules->is_legal(board, move, side, rules->context);
}

/* 对无历史记录的静态导入棋盘扫描胜负状态 */
GameResult rules_position_result(const RuleSet *rules, const Board *board)
{
    int row, col;
    if (rules->position_result) return rules->position_result(board, rules->context);
    for (row = 0; row < board->size; ++row) {
        for (col = 0; col < board->size; ++col) {
            Move move = {row, col};
            GameResult result;
            if (board_at(board, move) == STONE_EMPTY) continue;
            result = rules_after_move(rules, board, move);
            if (result == GAME_BLACK_WIN || result == GAME_WHITE_WIN) return result;
        }
    }
    return board_is_full(board) ? GAME_DRAW : GAME_ONGOING;
}

/* 提取终局结果对应的胜方棋色 */
Stone result_winner(GameResult result)
{
    if (result == GAME_BLACK_WIN) return STONE_BLACK;
    if (result == GAME_WHITE_WIN) return STONE_WHITE;
    return STONE_EMPTY;
}

/* 当前方无合法着法时返回规则定义的终局结果（默认和棋） */
GameResult rules_no_moves_result(const RuleSet *rules, const Board *board, Stone side)
{
    return rules->no_moves_result ? rules->no_moves_result(board, side, rules->context) : GAME_DRAW;
}

/* 返回对局结果的字符串标识 */
const char *result_name(GameResult result)
{
    switch (result) {
        case GAME_DRAW: return "draw";
        case GAME_BLACK_WIN: return "black_win";
        case GAME_WHITE_WIN: return "white_win";
        default: return "ongoing";
    }
}
