#include "gomoku/board.h"
#include <string.h>

Stone stone_other(Stone side)
{
    if (side == STONE_BLACK) return STONE_WHITE;
    if (side == STONE_WHITE) return STONE_BLACK;
    return STONE_EMPTY;
}

const char *stone_name(Stone side)
{
    if (side == STONE_BLACK) return "black";
    if (side == STONE_WHITE) return "white";
    return "empty";
}

Move move_none(void) { Move move = {-1, -1}; return move; }
int move_equal(Move a, Move b) { return a.row == b.row && a.col == b.col; }

int board_init(Board *board, int size)
{
    if (!board || size < GOMOKU_MIN_SIZE || size > GOMOKU_MAX_SIZE) return 0;
    memset(board, 0, sizeof(*board));
    board->size = size;
    return 1;
}

int board_contains(const Board *board, Move move)
{
    return board && move.row >= 0 && move.col >= 0 &&
           move.row < board->size && move.col < board->size;
}

Stone board_at(const Board *board, Move move)
{
    return board_contains(board, move) ? board->cells[move.row][move.col] : STONE_EMPTY;
}

int board_is_full(const Board *board)
{
    return board && board->move_count == board->size * board->size;
}

int board_place(Board *board, Move move, Stone side)
{
    if (!board_contains(board, move) || stone_other(side) == STONE_EMPTY ||
        board->cells[move.row][move.col] != STONE_EMPTY) return 0;
    board->cells[move.row][move.col] = side;
    ++board->move_count;
    return 1;
}

int board_remove(Board *board, Move move)
{
    if (!board_contains(board, move) || board_at(board, move) == STONE_EMPTY) return 0;
    board->cells[move.row][move.col] = STONE_EMPTY;
    --board->move_count;
    return 1;
}
