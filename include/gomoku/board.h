#ifndef GOMOKU_BOARD_H
#define GOMOKU_BOARD_H

/* 棋盘尺寸范围与最大交叉点数量限制 */
#define GOMOKU_MIN_SIZE 5
#define GOMOKU_MAX_SIZE 19
#define GOMOKU_MAX_CELLS (GOMOKU_MAX_SIZE * GOMOKU_MAX_SIZE)

/* 棋盘格点状态：空位、黑子、白子 */
typedef enum { STONE_EMPTY = 0, STONE_BLACK = 1, STONE_WHITE = 2 } Stone;

/* 棋盘内部坐标，行列均从 0 开始 */
typedef struct { int row; int col; } Move;

/* 棋盘存储结构：仅维护尺寸、已落子数与二维格点数组 */
typedef struct {
    int size;
    int move_count;
    Stone cells[GOMOKU_MAX_SIZE][GOMOKU_MAX_SIZE];
} Board;

/* 返回对手棋色；输入空位则返回空位 */
Stone stone_other(Stone side);
/* 返回棋色的英文名称（"black"/"white"/"empty"） */
const char *stone_name(Stone side);
/* 返回表示无效坐标的哨兵值 (-1, -1) */
Move move_none(void);
/* 判断两个坐标是否完全一致 */
int move_equal(Move a, Move b);

/* 初始化指定尺寸的空棋盘，合法尺寸返回 1，否则返回 0 */
int board_init(Board *board, int size);
/* 判断坐标是否位于棋盘边界内 */
int board_contains(const Board *board, Move move);
/* 读取指定格点的棋子状态，越界时返回 STONE_EMPTY */
Stone board_at(const Board *board, Move move);
/* 判断棋盘所有交叉点是否已填满 */
int board_is_full(const Board *board);
/* 仅执行基础落子与提子操作；合法性、轮次与胜负裁决由规则层和对局层负责 */
int board_place(Board *board, Move move, Stone side);
int board_remove(Board *board, Move move);

#endif
