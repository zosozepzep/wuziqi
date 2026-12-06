/* Prints network outputs for positions read from standard input.
 * Input, one position per line: size side count row col row col ...
 * (moves alternate starting with black; side is 1 black, 2 white to move).
 * Output per line: score out, then size*size move scores (0 on stones). */
#include "nn.h"
#include <stdio.h>

int main(void)
{
    static NnState state;
    int size, side, count;
    if (!nn_self_check()) { fputs("pattern table mismatch\n", stderr); return 2; }
    while (scanf("%d %d %d", &size, &side, &count) == 3) {
        Board board;
        int index, row, col;
        if (!board_init(&board, size) || (side != 1 && side != 2)) return 2;
        for (index = 0; index < count; ++index) {
            Move move;
            if (scanf("%d %d", &move.row, &move.col) != 2 ||
                !board_place(&board, move, index % 2 ? STONE_WHITE : STONE_BLACK)) return 2;
        }
        nn_init(&state, &board);
        printf("%d %d", nn_evaluate(&state, (Stone)side), nn_output(&state, (Stone)side));
        for (row = 0; row < size; ++row)
            for (col = 0; col < size; ++col) {
                Move move = {row, col};
                printf(" %d", board_at(&board, move) == STONE_EMPTY ? nn_policy(&state, move, (Stone)side) : 0);
            }
        putchar('\n');
    }
    return 0;
}
