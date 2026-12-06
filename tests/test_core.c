#include "gomoku/ai.h"
#include "gomoku/game.h"
#include "gomoku/line_rules.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); exit(1); \
} } while (0)

static Move at(int row, int col) { Move move = {row, col}; return move; }
static void put(Board *board, int row, int col, Stone side)
{
    CHECK(board_place(board, at(row, col), side));
}

static SearchResult choose(const Board *board, Stone side, const RuleSet *rules,
                            SearchLimits limits)
{
    Board before = *board;
    SearchResult result;
    CHECK(ai_choose_move(board, side, rules, &limits, NULL, &result) == AI_OK);
    CHECK(memcmp(board, &before, sizeof(before)) == 0);
    CHECK(rules_is_legal(rules, board, result.move, side));
    CHECK(!limits.node_limit || result.nodes <= limits.node_limit);
    return result;
}

static void test_board(void)
{
    Board board, before;
    CHECK(!board_init(&board, 4));
    CHECK(!board_init(&board, 20));
    CHECK(board_init(&board, 19));
    before = board;
    CHECK(!board_place(&board, at(-1, 0), STONE_BLACK));
    CHECK(!board_place(&board, at(0, 19), STONE_BLACK));
    CHECK(!board_place(&board, at(0, 0), STONE_EMPTY));
    CHECK(memcmp(&board, &before, sizeof(board)) == 0);
    put(&board, 18, 18, STONE_BLACK);
    CHECK(board.move_count == 1);
    CHECK(!board_place(&board, at(18, 18), STONE_WHITE));
    CHECK(board_remove(&board, at(18, 18)));
    CHECK(!board_remove(&board, at(18, 18)));
    CHECK(memcmp(&board, &before, sizeof(board)) == 0);
}

static void test_rules(void)
{
    static const int directions[4][2] = {{0, 1}, {1, 0}, {1, 1}, {1, -1}};
    int direction, i;
    for (direction = 0; direction < 4; ++direction) {
        Board board;
        Move move = move_none();
        board_init(&board, 15);
        for (i = 0; i < 5; ++i) {
            move = at(i * directions[direction][0], 7 + i * directions[direction][1]);
            CHECK(board_place(&board, move, STONE_WHITE));
            CHECK(rules_after_move(rules_freestyle(), &board, move) ==
                  (i == 4 ? GAME_WHITE_WIN : GAME_ONGOING));
        }
        CHECK(rules_position_result(rules_exact_five(), &board) == GAME_WHITE_WIN);
    }
    {
        Board board;
        board_init(&board, 15);
        for (i = 0; i < 6; ++i) put(&board, 7, i, STONE_BLACK);
        CHECK(rules_position_result(rules_freestyle(), &board) == GAME_BLACK_WIN);
        CHECK(rules_position_result(rules_exact_five(), &board) == GAME_ONGOING);
        /* An overline in one direction must not mask an exact five in another. */
        for (i = 3; i < 7; ++i) put(&board, i, 3, STONE_BLACK);
        CHECK(rules_after_move(rules_exact_five(), &board, at(7, 3)) == GAME_BLACK_WIN);
    }
}

static void test_game_and_draw(void)
{
    Game game;
    Game snapshot;
    Board draw;
    SearchResult result;
    SearchLimits limits = ai_default_limits();
    int i, row, col;
    CHECK(game_init(&game, 15, rules_freestyle()));
    CHECK(!game_undo(&game));
    for (i = 0; i < 4; ++i) {
        CHECK(game_play(&game, at(7, i)) == PLAY_OK);
        CHECK(game_play(&game, at(0, i * 2)) == PLAY_OK);
    }
    snapshot = game;
    CHECK(game_play(&game, at(7, 0)) == PLAY_ILLEGAL);
    CHECK(memcmp(&game, &snapshot, sizeof(game)) == 0);
    CHECK(game_play(&game, at(7, 4)) == PLAY_OK);
    CHECK(game.result == GAME_BLACK_WIN);
    CHECK(game_play(&game, at(14, 14)) == PLAY_GAME_OVER);
    CHECK(ai_choose_move(&game.board, game.to_move, game.rules, &limits, NULL, &result) == AI_NO_MOVE);
    CHECK(game_undo(&game));
    CHECK(game.result == GAME_ONGOING && game.to_move == STONE_BLACK);
    CHECK(game.board.move_count == 8);
    CHECK(game_play(&game, at(8, 4)) == PLAY_OK);
    CHECK(game.result == GAME_ONGOING);

    board_init(&draw, 5);
    for (row = 0; row < 5; ++row)
        for (col = 0; col < 5; ++col)
            put(&draw, row, col, (row + 2 * col) % 4 < 2 ? STONE_BLACK : STONE_WHITE);
    CHECK(board_is_full(&draw));
    CHECK(rules_position_result(rules_freestyle(), &draw) == GAME_DRAW);
    CHECK(ai_choose_move(&draw, STONE_WHITE, rules_freestyle(), &limits, NULL, &result) == AI_NO_MOVE);
}

static void test_immediate_tactics(void)
{
    Board board;
    SearchResult result;
    SearchLimits limits = ai_default_limits();
    int i;
    limits.max_depth = 2;
    limits.max_candidates = 1;
    board_init(&board, 15);
    for (i = 0; i < 4; ++i) put(&board, 7, i, STONE_BLACK);
    for (i = 0; i < 4; ++i) put(&board, 10, i, STONE_WHITE);
    result = choose(&board, STONE_BLACK, rules_freestyle(), limits);
    CHECK(move_equal(result.move, at(7, 4))); /* Win before defending. */
    CHECK(result.score > AI_MATE_SCORE / 2);

    board_init(&board, 15);
    for (i = 0; i < 4; ++i) put(&board, 0, i, STONE_WHITE);
    put(&board, 7, 7, STONE_BLACK);
    result = choose(&board, STONE_BLACK, rules_freestyle(), limits);
    CHECK(move_equal(result.move, at(0, 4))); /* Required even with candidate cap 1. */

    board_init(&board, 15);
    put(&board, 7, 3, STONE_BLACK);
    put(&board, 7, 4, STONE_BLACK);
    put(&board, 7, 6, STONE_BLACK);
    put(&board, 7, 7, STONE_BLACK);
    result = choose(&board, STONE_BLACK, rules_freestyle(), limits);
    CHECK(move_equal(result.move, at(7, 5))); /* Broken four. */

    board_init(&board, 15);
    for (i = 4; i < 8; ++i) put(&board, 7, i, STONE_WHITE);
    result = choose(&board, STONE_BLACK, rules_freestyle(), limits);
    CHECK(result.score < -AI_MATE_SCORE / 2);
    CHECK(move_equal(result.move, at(7, 3)) || move_equal(result.move, at(7, 8)));

    /* A six-stone completion is not a win under exact-five. */
    board_init(&board, 15);
    put(&board, 7, 1, STONE_BLACK);
    put(&board, 7, 2, STONE_BLACK);
    put(&board, 7, 3, STONE_BLACK);
    put(&board, 7, 5, STONE_BLACK);
    put(&board, 7, 6, STONE_BLACK);
    for (i = 0; i < 4; ++i) put(&board, 0, i, STONE_WHITE);
    result = choose(&board, STONE_BLACK, rules_exact_five(), limits);
    CHECK(move_equal(result.move, at(0, 4)));
}

static void test_search_and_evaluation(void)
{
    Board board;
    EvaluationWeights weights = evaluation_default_weights();
    SearchLimits limits = ai_default_limits();
    SearchResult first, second;
    board_init(&board, 15);
    limits.max_depth = 2;
    first = choose(&board, STONE_BLACK, rules_freestyle(), limits);
    CHECK(move_equal(first.move, at(7, 7)));
    CHECK(first.completed_depth == 2);
    put(&board, 7, 5, STONE_BLACK);
    put(&board, 7, 6, STONE_BLACK);
    put(&board, 7, 8, STONE_BLACK);
    put(&board, 0, 0, STONE_WHITE);
    put(&board, 0, 2, STONE_WHITE);
    CHECK(evaluate_position(&board, STONE_BLACK, &weights) > 0);
    CHECK(evaluate_position(&board, STONE_BLACK, &weights) ==
          -evaluate_position(&board, STONE_WHITE, &weights));
    first = choose(&board, STONE_BLACK, rules_freestyle(), limits);
    second = choose(&board, STONE_BLACK, rules_freestyle(), limits);
    CHECK(move_equal(first.move, at(7, 7)));
    CHECK(first.score > AI_MATE_SCORE / 2);
    CHECK(move_equal(first.move, second.move) && first.score == second.score);
    CHECK(first.nodes == second.nodes);
}

static Move transformed(Move move, int transform)
{
    int i;
    if (transform >= 4) move.col = 8 - move.col;
    for (i = 0; i < transform % 4; ++i) {
        int row = move.row;
        move.row = move.col;
        move.col = 8 - row;
    }
    return move;
}

static void test_tactical_symmetry(void)
{
    int transform, color, i;
    const int offsets[4] = {1, 2, 4, 5};
    SearchLimits limits = ai_default_limits();
    limits.max_depth = 1;
    limits.max_candidates = 1;
    for (transform = 0; transform < 8; ++transform) {
        for (color = STONE_BLACK; color <= STONE_WHITE; ++color) {
            Board board;
            SearchResult result;
            Move gap = transformed(at(3, 3), transform);
            board_init(&board, 9);
            for (i = 0; i < 4; ++i)
                CHECK(board_place(&board, transformed(at(offsets[i], offsets[i]), transform), (Stone)color));
            result = choose(&board, (Stone)color, rules_freestyle(), limits);
            CHECK(move_equal(result.move, gap));
            result = choose(&board, stone_other((Stone)color), rules_freestyle(), limits);
            CHECK(move_equal(result.move, gap));
        }
    }
}

typedef struct { uint64_t current; } FakeClock;
static uint64_t ticking_clock(void *context)
{
    FakeClock *clock = (FakeClock *)context;
    return clock->current++;
}

static void test_limits(void)
{
    Board board;
    SearchLimits limits = ai_default_limits();
    SearchResult result;
    FakeClock clock = {0};
    board_init(&board, 15);
    put(&board, 7, 7, STONE_BLACK);
    limits.node_limit = 1;
    result = choose(&board, STONE_WHITE, rules_freestyle(), limits);
    CHECK(result.stop == AI_STOP_NODES && result.completed_depth == 0 && result.nodes == 1);

    limits.node_limit = 100;
    result = choose(&board, STONE_WHITE, rules_freestyle(), limits);
    CHECK(result.stop == AI_STOP_NODES && result.completed_depth >= 1);
    {
        SearchLimits completed = ai_default_limits();
        SearchResult previous;
        completed.max_depth = result.completed_depth;
        previous = choose(&board, STONE_WHITE, rules_freestyle(), completed);
        CHECK(move_equal(result.move, previous.move) && result.score == previous.score);
    }
    limits.node_limit = 0;
    limits.now_ms = ticking_clock;
    limits.clock_context = &clock;
    limits.time_limit_ms = 1;
    result = choose(&board, STONE_WHITE, rules_freestyle(), limits);
    CHECK(result.stop == AI_STOP_TIME && result.completed_depth == 0);
    clock.current = 0;
    limits.time_limit_ms = 400;
    result = choose(&board, STONE_WHITE, rules_freestyle(), limits);
    CHECK(result.stop == AI_STOP_TIME && result.completed_depth >= 1);
    limits.now_ms = NULL;
    CHECK(ai_choose_move(&board, STONE_WHITE, rules_freestyle(), &limits, NULL, &result) == AI_INVALID_ARGUMENT);
    limits = ai_default_limits();
    limits.max_depth = 0;
    CHECK(ai_choose_move(&board, STONE_WHITE, rules_freestyle(), &limits, NULL, &result) == AI_INVALID_ARGUMENT);
}

static int restricted_legal(const Board *board, Move move, Stone side, const void *context)
{
    const Move *forbidden = (const Move *)context;
    (void)board;
    (void)side;
    return !move_equal(move, *forbidden);
}

static GameResult three_in_row(const Board *board, Move move, const void *context)
{
    Stone side = board_at(board, move);
    int left = move.col, right = move.col;
    (void)context;
    while (left > 0 && board->cells[move.row][left - 1] == side) --left;
    while (right + 1 < board->size && board->cells[move.row][right + 1] == side) ++right;
    if (right - left + 1 >= 3) return side == STONE_BLACK ? GAME_BLACK_WIN : GAME_WHITE_WIN;
    return board_is_full(board) ? GAME_DRAW : GAME_ONGOING;
}

static int legality_calls;
static int counted_legal(const Board *board, Move move, Stone side, const void *context)
{
    const Move *allowed_far = (const Move *)context;
    (void)side;
    ++legality_calls;
    if (board_at(board, move) != STONE_EMPTY) return 0;
    /* With a context, only that one point is legal: it lies far from every stone. */
    return !allowed_far || move_equal(move, *allowed_far);
}

/* Exact "legal and wins" query, so threat detection does not go through the
 * counted legality callback and the count isolates move generation. */
static int counted_winning(const Board *board, Move move, Stone side, const void *context)
{
    const Move *allowed_far = (const Move *)context;
    int left = move.col, right = move.col;
    if (board_at(board, move) != STONE_EMPTY || (allowed_far && !move_equal(move, *allowed_far))) return 0;
    while (left > 0 && board->cells[move.row][left - 1] == side) --left;
    while (right + 1 < board->size && board->cells[move.row][right + 1] == side) ++right;
    return right - left + 1 >= 3;
}

static void test_legality_is_checked_only_near_stones(void)
{
    Board board;
    Move far = {0, 14};
    RuleSet rules = {"counted", counted_legal, three_in_row, NULL, 0, 0, 0, 0, counted_winning, 0};
    SearchLimits limits = ai_default_limits();
    SearchResult result;
    limits.max_depth = 2;
    limits.vcf_depth = 0;
    limits.use_incremental = 1;
    board_init(&board, 15);
    put(&board, 7, 7, STONE_BLACK);
    put(&board, 9, 9, STONE_WHITE);
    legality_calls = 0;
    result = choose(&board, STONE_BLACK, &rules, limits);
    CHECK(result.nodes > 10);
    /* At most 49 points lie within two steps of the two stones and the few
     * added by the search; scanning all 225 per node would far exceed this. */
    CHECK((uint64_t)legality_calls < result.nodes * 80 + 1000);
    /* When no nearby point is legal the search still finds the distant one. */
    rules.context = &far;
    result = choose(&board, STONE_BLACK, &rules, limits);
    CHECK(move_equal(result.move, far));
}

static void test_rule_injection(void)
{
    Board board;
    Game game;
    Move forbidden = {7, 7};
    RuleSet rules = {"test-three", restricted_legal, three_in_row, &forbidden, 0, 0, 0, 0, 0, 0};
    SearchLimits limits = ai_default_limits();
    SearchResult result;
    limits.max_depth = 2;
    board_init(&board, 15);
    result = choose(&board, STONE_BLACK, &rules, limits);
    CHECK(!move_equal(result.move, forbidden));
    put(&board, 7, 5, STONE_BLACK);
    put(&board, 7, 6, STONE_BLACK);
    result = choose(&board, STONE_BLACK, &rules, limits);
    CHECK(move_equal(result.move, at(7, 4))); /* Alternative winning point is forbidden. */
    CHECK(game_init(&game, 15, &rules));
    CHECK(game_play(&game, forbidden) == PLAY_ILLEGAL);
}

static void test_selfplay(void)
{
    Game game;
    SearchLimits limits = ai_default_limits();
    int moves = 0;
    limits.max_depth = 2;
    limits.node_limit = 100;
    limits.max_candidates = 8;
    CHECK(game_init(&game, 9, rules_freestyle()));
    while (game.result == GAME_ONGOING && moves < 81) {
        SearchResult result = choose(&game.board, game.to_move, game.rules, limits);
        CHECK(game_play(&game, result.move) == PLAY_OK);
        ++moves;
        CHECK(game.board.move_count == moves);
    }
    CHECK(game.result != GAME_ONGOING);
    CHECK(rules_position_result(game.rules, &game.board) == game.result);
}

int main(void)
{
    test_board();
    test_rules();
    test_game_and_draw();
    test_immediate_tactics();
    test_search_and_evaluation();
    test_tactical_symmetry();
    test_limits();
    test_rule_injection();
    test_legality_is_checked_only_near_stones();
    test_selfplay();
    puts("PASS: board, rules, lifecycle, tactics, search, symmetry, limits, injected rules, selfplay");
    return 0;
}
