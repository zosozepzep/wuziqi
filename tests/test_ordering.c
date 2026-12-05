/* Window-based move ordering: broken shapes must be visible to the search. */
#include "gomoku/evaluate.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
static Move at(int r, int c) { Move m = {r,c}; return m; }

static void test_jump_four(void)
{
    Board b; EvaluationWeights w = evaluation_default_weights();
    board_init(&b, 15);
    board_place(&b, at(7,3), STONE_WHITE); board_place(&b, at(7,4), STONE_WHITE);
    board_place(&b, at(7,5), STONE_WHITE); board_place(&b, at(7,2), STONE_BLACK);
    CHECK(evaluate_creates_four(&b, at(7,7), STONE_WHITE));    /* OOO.O */
    CHECK(evaluate_creates_four(&b, at(7,6), STONE_WHITE));    /* OOOO  */
    CHECK(!evaluate_creates_four(&b, at(7,8), STONE_WHITE));
    CHECK(!evaluate_creates_four(&b, at(7,7), STONE_BLACK));
    CHECK(!evaluate_creates_four(&b, at(7,4), STONE_WHITE));   /* occupied */
    CHECK(evaluate_move_order_windows(&b, at(7,7), STONE_WHITE, &w) >= w.closed_four);
    CHECK(evaluate_move_order_windows(&b, at(7,7), STONE_BLACK, &w) >= w.closed_four);  /* defender sees it */
    CHECK(evaluate_move_order(&b, at(7,7), STONE_WHITE, &w) < w.closed_four);           /* old ordering missed it */
    CHECK(evaluate_move_order_windows(&b, at(7,7), STONE_WHITE, &w) >
          evaluate_move_order_windows(&b, at(9,9), STONE_WHITE, &w));
}

static void test_open_four_and_edges(void)
{
    Board b; EvaluationWeights w = evaluation_default_weights();
    board_init(&b, 15);
    board_place(&b, at(7,5), STONE_BLACK); board_place(&b, at(7,6), STONE_BLACK); board_place(&b, at(7,7), STONE_BLACK);
    CHECK(evaluate_move_order_windows(&b, at(7,8), STONE_BLACK, &w) >= w.open_four);
    CHECK(evaluate_move_order_windows(&b, at(7,8), STONE_BLACK, &w) < 100000);
    board_place(&b, at(7,8), STONE_BLACK);
    CHECK(evaluate_move_order_windows(&b, at(7,9), STONE_BLACK, &w) >= 100000);          /* completes five */
    board_init(&b, 15);
    board_place(&b, at(0,0), STONE_BLACK); board_place(&b, at(0,1), STONE_BLACK); board_place(&b, at(0,2), STONE_BLACK);
    CHECK(evaluate_creates_four(&b, at(0,3), STONE_BLACK));
    CHECK(evaluate_move_order_windows(&b, at(0,3), STONE_BLACK, &w) < w.open_four);     /* edge blocks one side */
    CHECK(!evaluate_creates_four(&b, at(-1,3), STONE_BLACK));
    CHECK(!evaluate_creates_four(&b, at(0,15), STONE_BLACK));
}

static Move transform(Move m, int symmetry)
{
    int i;
    if (symmetry >= 4) m.col = 14 - m.col;
    for (i = 0; i < symmetry % 4; ++i) { int row = m.row; m.row = m.col; m.col = 14 - row; }
    return m;
}

static void test_symmetry(void)
{
    Board original, image;
    EvaluationWeights w = evaluation_default_weights();
    unsigned state = 20261206u;
    int placed = 0, symmetry, row, col, side;
    board_init(&original, 15);
    while (placed < 30) {
        Move m;
        state = state * 1664525u + 1013904223u;
        m = at((int)((state >> 8) % 15), (int)((state >> 16) % 15));
        if (board_place(&original, m, placed % 2 ? STONE_WHITE : STONE_BLACK)) ++placed;
    }
    for (symmetry = 1; symmetry < 8; ++symmetry) {
        board_init(&image, 15);
        for (row = 0; row < 15; ++row) for (col = 0; col < 15; ++col)
            if (board_at(&original, at(row,col)) != STONE_EMPTY)
                board_place(&image, transform(at(row,col), symmetry), board_at(&original, at(row,col)));
        for (row = 0; row < 15; ++row) for (col = 0; col < 15; ++col) for (side = STONE_BLACK; side <= STONE_WHITE; ++side) {
            Move m = at(row,col), t = transform(m, symmetry);
            if (board_at(&original, m) != STONE_EMPTY) continue;
            CHECK(evaluate_move_order_windows(&original, m, (Stone)side, &w) ==
                  evaluate_move_order_windows(&image, t, (Stone)side, &w));
            CHECK(evaluate_creates_four(&original, m, (Stone)side) == evaluate_creates_four(&image, t, (Stone)side));
        }
    }
}

int main(void)
{
    test_jump_four();
    test_open_four_and_edges();
    test_symmetry();
    puts("move ordering passed");
    return 0;
}
