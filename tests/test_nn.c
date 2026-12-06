/* Network inference: incremental updates must equal a fresh computation. */
#include "nn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static unsigned long long seed = 20261206ULL;
static int random_below(int bound)
{
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    return (int)((seed >> 33) % (unsigned long long)bound);
}

/* Only the entries of on-board points are defined, so compare those. */
static void check_same(const NnState *a, const NnState *b, int size)
{
    int row, col;
    CHECK(memcmp(a->acc, b->acc, sizeof(a->acc)) == 0);
    for (row = 0; row < size; ++row)
        for (col = 0; col < size; ++col)
            CHECK(memcmp(a->raw[row * GOMOKU_MAX_SIZE + col], b->raw[row * GOMOKU_MAX_SIZE + col],
                         sizeof(a->raw[0])) == 0);
}

static void play_random_games(int size, int games, int max_moves)
{
    static NnState state, fresh, empty;
    Move played[GOMOKU_MAX_CELLS];
    Board board;
    int game, count;
    for (game = 0; game < games; ++game) {
        CHECK(board_init(&board, size));
        nn_init(&state, &board);
        empty = state;
        for (count = 0; count < max_moves && count < size * size; ++count) {
            Move move;
            do { move.row = random_below(size); move.col = random_below(size); }
            while (board_at(&board, move) != STONE_EMPTY);
            CHECK(board_place(&board, move, count % 2 ? STONE_WHITE : STONE_BLACK));
            nn_update(&state, &board, move);
            played[count] = move;
            nn_init(&fresh, &board);
            check_same(&state, &fresh, size);
            CHECK(abs(nn_evaluate(&state, STONE_BLACK)) <= 1000000);
            CHECK(abs(nn_evaluate(&state, STONE_WHITE)) <= 1000000);
        }
        while (count--) {
            CHECK(board_remove(&board, played[count]));
            nn_update(&state, &board, played[count]);
        }
        check_same(&state, &empty, size);
    }
}

static void test_uniform_boards(void)
{
    static NnState state;
    Board board;
    int row, col, stone;
    for (stone = STONE_BLACK; stone <= STONE_WHITE; ++stone) {
        CHECK(board_init(&board, 19));
        for (row = 0; row < 19; ++row)
            for (col = 0; col < 19; ++col) {
                Move move = {row, col};
                CHECK(board_place(&board, move, (Stone)stone));
            }
        nn_init(&state, &board);
        CHECK(abs(nn_evaluate(&state, STONE_BLACK)) <= 1000000);
        CHECK(abs(nn_evaluate(&state, STONE_WHITE)) <= 1000000);
    }
}

static void test_policy_follows_patterns(void)
{
    static NnState state, shifted;
    Board board;
    Move centre = {7, 7}, stone = {7, 8}, far = {0, 0}, moved = {8, 8}, moved_stone = {8, 9};
    int before;
    CHECK(board_init(&board, 15));
    nn_init(&state, &board);
    before = nn_policy(&state, centre, STONE_BLACK);
    CHECK(board_place(&board, far, STONE_WHITE));
    nn_update(&state, &board, far);
    CHECK(nn_policy(&state, centre, STONE_BLACK) == before); /* out of reach */
    CHECK(board_place(&board, stone, STONE_BLACK));
    nn_update(&state, &board, stone);
    /* The same local shape one step down the diagonal scores the same. */
    CHECK(board_init(&board, 15));
    CHECK(board_place(&board, moved_stone, STONE_BLACK));
    nn_init(&shifted, &board);
    CHECK(nn_policy(&state, centre, STONE_BLACK) == nn_policy(&shifted, moved, STONE_BLACK));
    CHECK(nn_policy(&state, centre, STONE_WHITE) == nn_policy(&shifted, moved, STONE_WHITE));
}

int main(void)
{
    CHECK(nn_self_check());
    play_random_games(15, 200, 225);
    play_random_games(9, 20, 81);
    play_random_games(19, 20, 361);
    play_random_games(5, 20, 25);
    test_uniform_boards();
    test_policy_follows_patterns();
    puts("nn tests passed");
    return 0;
}
