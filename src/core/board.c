/* 棋盘基础存储与格点操作实现，不包含规则或轮次逻辑。 */
#include "gomoku/board.h"
#include <string.h>

/* 返回对手棋色 */
Stone stone_other(Stone side)
{
    if (side == STONE_BLACK) return STONE_WHITE;
    if (side == STONE_WHITE) return STONE_BLACK;
    return STONE_EMPTY;
}

/* 返回棋色的英文字符串表示，供终端与协议输出 */
const char *stone_name(Stone side)
{
    if (side == STONE_BLACK) return "black";
    if (side == STONE_WHITE) return "white";
    return "empty";
}

/* 构造无效坐标哨兵 */
Move move_none(void) { Move move = {-1, -1}; return move; }

/* 比较两个坐标是否相同 */
int move_equal(Move a, Move b) { return a.row == b.row && a.col == b.col; }

/* 按指定边长清零并初始化棋盘 */
int board_init(Board *board, int size)
{
    if (!board || size < GOMOKU_MIN_SIZE || size > GOMOKU_MAX_SIZE) return 0;
    memset(board, 0, sizeof(*board));
    board->size = size;
    return 1;
}

/* 判断坐标是否在有效棋盘范围内 */
int board_contains(const Board *board, Move move)
{
    return board && move.row >= 0 && move.col >= 0 &&
           move.row < board->size && move.col < board->size;
}

/* 读取格点状态，越界时安全返回空位 */
Stone board_at(const Board *board, Move move)
{
    return board_contains(board, move) ? board->cells[move.row][move.col] : STONE_EMPTY;
}

/* 判断棋盘是否已落满所有格点 */
int board_is_full(const Board *board)
{
    return board && board->move_count == board->size * board->size;
}

/* 在合法空位放置棋子并递增总手数 */
int board_place(Board *board, Move move, Stone side)
{
    if (!board_contains(board, move) || stone_other(side) == STONE_EMPTY ||
        board->cells[move.row][move.col] != STONE_EMPTY) return 0;
    board->cells[move.row][move.col] = side;
    ++board->move_count;
    return 1;
}

/* 移除指定位置的棋子并递减总手数 */
int board_remove(Board *board, Move move)
{
    if (!board_contains(board, move) || board_at(board, move) == STONE_EMPTY) return 0;
    board->cells[move.row][move.col] = STONE_EMPTY;
    --board->move_count;
    return 1;
}
