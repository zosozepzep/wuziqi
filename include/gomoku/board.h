#ifndef GOMOKU_BOARD_H
#define GOMOKU_BOARD_H

#define GOMOKU_MIN_SIZE 5
#define GOMOKU_MAX_SIZE 19
#define GOMOKU_MAX_CELLS (GOMOKU_MAX_SIZE * GOMOKU_MAX_SIZE)

typedef enum { STONE_EMPTY = 0, STONE_BLACK = 1, STONE_WHITE = 2 } Stone;
typedef struct { int row; int col; } Move;

typedef struct {
    int size;
    int move_count;
    Stone cells[GOMOKU_MAX_SIZE][GOMOKU_MAX_SIZE];
} Board;

Stone stone_other(Stone side);
const char *stone_name(Stone side);
Move move_none(void);
int move_equal(Move a, Move b);
int board_init(Board *board, int size);
int board_contains(const Board *board, Move move);
Stone board_at(const Board *board, Move move);
int board_is_full(const Board *board);
/* Storage operations only. Legality, turn order and game end belong elsewhere. */
int board_place(Board *board, Move move, Stone side);
int board_remove(Board *board, Move move);

#endif
