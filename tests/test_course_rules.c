#include "gomoku/renju_rules.h"
#include "gomoku/game.h"
#include "gomoku/ai.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static Move coord(const char *s) { Move m = {atoi(s + 1) - 1, s[0] - 'A'}; return m; }
static void stones(Board *board, const char *text, Stone side)
{
    while (*text) {
        CHECK(board_place(board, coord(text), side));
        while (*text && *text != ' ') ++text;
        while (*text == ' ') ++text;
    }
}

static Move transform(Move m, int symmetry)
{
    int i;
    if (symmetry >= 4) m.col = 14 - m.col;
    for (i = 0; i < symmetry % 4; ++i) { int row = m.row; m.row = m.col; m.col = 14 - row; }
    return m;
}

static void fixture(const char *black, const char *white, const char *last, RenjuFoul expected)
{
    Board original;
    int symmetry, row, col;
    board_init(&original, 15);
    stones(&original, black, STONE_BLACK);
    stones(&original, white, STONE_WHITE);
    for (symmetry = 0; symmetry < 8; ++symmetry) {
        Board board, before;
        Move move = transform(coord(last), symmetry);
        RenjuRuleConfig config = {0, WHITE_OPEN_ANY, 0};
        RuleSet rules = rules_renju(&config);
        board_init(&board, 15);
        for (row = 0; row < 15; ++row) for (col = 0; col < 15; ++col) {
            Move at = {row, col};
            Stone side = board_at(&original, at);
            if (side != STONE_EMPTY) CHECK(board_place(&board, transform(at, symmetry), side));
        }
        before = board;
        CHECK(rules_is_playable(&rules, &board, move, STONE_BLACK));
        CHECK(rules_is_legal(&rules, &board, move, STONE_BLACK) == (expected == RENJU_NO_FOUL));
        CHECK(memcmp(&board, &before, sizeof(board)) == 0);
        CHECK(board_place(&board, move, STONE_BLACK));
        before = board;
        if (renju_foul_after_move(&board, move) != expected) {
            fprintf(stderr, "fixture black=%s white=%s last=%s symmetry=%d\n", black, white, last, symmetry);
            CHECK(renju_foul_after_move(&board, move) == expected);
        }
        CHECK(memcmp(&board, &before, sizeof(board)) == 0);
        if (expected != RENJU_NO_FOUL) CHECK(rules_after_move(&rules, &board, move) == GAME_WHITE_WIN);
    }
}

static void shapes(void)
{
    fixture("G8 I8 H7 H9", "", "H8", RENJU_DOUBLE_THREE);
    fixture("G8 J8 H7 H9", "", "H8", RENJU_DOUBLE_THREE); /* jump three */
    fixture("F8 G8 I8 H6 H7 H9", "", "H8", RENJU_DOUBLE_FOUR);
    fixture("F8 G8 I8 H7 H9 G7 I9", "", "H8", RENJU_DOUBLE_THREE); /* 4-3-3 */
    fixture("F8 G8 I8", "", "H8", RENJU_NO_FOUL); /* two ends, one four */
    fixture("G8 I8 H7 H9", "H6 H10", "H8", RENJU_NO_FOUL);
    fixture("A8 C8 B7 B9", "", "B8", RENJU_NO_FOUL); /* edge */
    fixture("D8 F8 H7 H9", "", "H8", RENJU_NO_FOUL); /* spaced 1-3-5 */
    fixture("D8 F8 G8 H7 H9", "", "H8", RENJU_NO_FOUL); /* overline extension */
    fixture("D8 E8 F8 G8 I8", "", "H8", RENJU_OVERLINE);
    fixture("D8 E8 F8 G8 H5 H6 H7 H9 H10", "", "H8", RENJU_NO_FOUL); /* five first */
    /* forbiddenMoveRules.pdf p.9, three same-direction double fours. */
    fixture("B13 D13 F13 H13", "", "E13", RENJU_DOUBLE_FOUR);
    fixture("C8 D8 F8 I8 J8", "", "G8", RENJU_DOUBLE_FOUR);
    fixture("C4 D4 E4 I4 J4 K4", "", "G4", RENJU_DOUBLE_FOUR);
    /* p.12: a remote three becomes real; the last move is not its member. */
    fixture("D8 E8 G8 C5 D6 E7 F12 G11", "B4", "H10", RENJU_NO_FOUL);
    /* pp.13-14: recursive A -> B -> C -> D fake-three chain, translated to H8. */
    fixture("H9 I9 G8 J8 G7 J7 H6 I6", "", "H8", RENJU_NO_FOUL);
    fixture("H9 I9 G8 J8 G7 J7 H6 I6 H8", "", "I8", RENJU_DOUBLE_THREE);
    fixture("H9 I9 G8 J8 G7 J7 H6 I6 H8 I8", "", "I7", RENJU_NO_FOUL);
    fixture("H9 I9 G8 J8 G7 J7 H6 I6 H8 I8 I7", "", "H7", RENJU_DOUBLE_FOUR);
}

static Board full_board_without_line(void)
{
    Board board;
    int row, col;
    board_init(&board, 15);
    for (row = 0; row < 15; ++row) for (col = 0; col < 15; ++col) {
        Move at = {row, col};
        CHECK(board_place(&board, at, (row + 2 * col) % 4 < 2 ? STONE_BLACK : STONE_WHITE));
    }
    return board;
}
static Move last_move_of(const Board *board) { Move m = {board->size - 1, board->size - 1}; return m; }

static void game_and_opening(void)
{
    RenjuRuleConfig config = {1, WHITE_OPEN_UPPER, 0};
    RuleSet rules = rules_renju(&config);
    Game game;
    Board board;
    CHECK(game_init(&game, 15, &rules));
    CHECK(game_play(&game, coord("A1")) == PLAY_ILLEGAL);
    CHECK(game.board.move_count == 0);
    CHECK(game_play(&game, coord("H8")) == PLAY_OK);
    CHECK(game_play(&game, coord("H7")) == PLAY_ILLEGAL);
    CHECK(game_play(&game, coord("I8")) == PLAY_ILLEGAL);
    CHECK(game_play(&game, coord("I9")) == PLAY_OK);
    CHECK(game_undo(&game));
    CHECK(game_play(&game, coord("A1")) == PLAY_ILLEGAL);
    config.white_opening = WHITE_OPEN_LOWER;
    CHECK(game_play(&game, coord("H7")) == PLAY_OK);
    config.center_first = 0;
    config.white_opening = WHITE_OPEN_ANY;
    game_init(&game, 15, &rules);
    stones(&game.board, "G8 I8 H7 H9", STONE_BLACK);
    board = game.board;
    CHECK(game_play(&game, coord("H8")) == PLAY_OK);
    CHECK(game.result == GAME_WHITE_WIN);
    CHECK(game_play(&game, coord("A1")) == PLAY_GAME_OVER);
    CHECK(game_undo(&game));
    CHECK(game.result == GAME_ONGOING && game.to_move == STONE_BLACK);
    CHECK(memcmp(&game.board, &board, sizeof(board)) == 0);
    board_init(&board, 15);
    stones(&board, "D8 E8 F8 G8 H8 I8", STONE_WHITE);
    CHECK(rules_after_move(&rules, &board, coord("H8")) == GAME_WHITE_WIN);
    CHECK(rules_position_result(&rules, &board) == GAME_WHITE_WIN);
    board_init(&board, 15);
    stones(&board, "D8 E8 F8 G8 H8", STONE_BLACK);
    CHECK(rules_position_result(&rules, &board) == GAME_BLACK_WIN);
    stones(&board, "I8", STONE_BLACK);
    CHECK(rules_after_move(&rules, &board, coord("I8")) == GAME_WHITE_WIN);
    config.plain_draw = 1;
    board = full_board_without_line();
    CHECK(board.move_count == 225);
    CHECK(rules_position_result(&rules, &board) == GAME_DRAW);
    CHECK(rules_after_move(&rules, &board, last_move_of(&board)) == GAME_DRAW);
}

static void test_full_board_counts_for_white(void)
{
    RenjuRuleConfig white_wins = {0, WHITE_OPEN_ANY, 0}, plain = {0, WHITE_OPEN_ANY, 1};
    RuleSet a = rules_renju(&white_wins), b = rules_renju(&plain), c = rules_renju(NULL);
    Board full = full_board_without_line();
    Move last = last_move_of(&full);
    CHECK(rules_after_move(&a, &full, last) == GAME_WHITE_WIN);
    CHECK(rules_position_result(&a, &full) == GAME_WHITE_WIN);
    CHECK(rules_no_moves_result(&a, &full, STONE_BLACK) == GAME_WHITE_WIN);
    CHECK(rules_after_move(&b, &full, last) == GAME_DRAW);
    CHECK(rules_position_result(&b, &full) == GAME_DRAW);
    CHECK(rules_no_moves_result(&b, &full, STONE_BLACK) == GAME_DRAW);
    CHECK(rules_after_move(&c, &full, last) == GAME_WHITE_WIN);
}

static void test_last_stone_five_beats_full_board(void)
{
    /* Column A becomes W B B B B B W from row 1: an exact black five completed by stone 225. */
    RuleSet rules = rules_renju(NULL);
    Board board = full_board_without_line();
    board_remove(&board, coord("A1")); board_remove(&board, coord("A3")); board_remove(&board, coord("A4"));
    stones(&board, "A1", STONE_WHITE);
    stones(&board, "A3", STONE_BLACK);
    CHECK(board.move_count == 224);
    CHECK(rules_position_result(&rules, &board) == GAME_ONGOING);
    CHECK(rules.is_winning_move(&board, coord("A4"), STONE_BLACK, rules.context));
    stones(&board, "A4", STONE_BLACK);
    CHECK(board.move_count == 225);
    CHECK(rules_after_move(&rules, &board, coord("A4")) == GAME_BLACK_WIN);
    CHECK(rules_position_result(&rules, &board) == GAME_BLACK_WIN);
}

static void search_contract(void)
{
    Board board, before;
    RenjuRuleConfig config = {0, WHITE_OPEN_ANY, 0};
    RuleSet rules = rules_renju(&config);
    SearchLimits limits = ai_default_limits();
    SearchResult result, plain;
    VcfResult proof;
    limits.max_depth = 2;
    limits.max_candidates = 8;
    limits.vcf_depth = 0;
    board_init(&board, 15);
    stones(&board, "G8 I8 H7 H9", STONE_BLACK);
    before = board;
    CHECK(ai_choose_move(&board, STONE_BLACK, &rules, &limits, NULL, &result) == AI_OK);
    CHECK(!move_equal(result.move, coord("H8")));
    CHECK(rules_is_legal(&rules, &board, result.move, STONE_BLACK));
    CHECK(memcmp(&board, &before, sizeof(board)) == 0);
    limits.use_incremental = 0;
    limits.use_ordering = 0;
    limits.tt_mb = 0;
    CHECK(ai_choose_move(&board, STONE_BLACK, &rules, &limits, NULL, &plain) == AI_OK);
    CHECK(result.score == plain.score);
    limits.vcf_depth = 8;
    CHECK(ai_find_vcf(&board, STONE_BLACK, &rules, &limits, &proof) == AI_OK);
    CHECK(proof.status != VCF_UNSUPPORTED);
    CHECK(!(rules.capabilities & RULES_LOCAL_LINES));
    /* H8 existed before separate endpoints were added. Rechecking it as if
     * it were the last move would falsely terminate this ongoing position. */
    stones(&board, "H8", STONE_BLACK);
    CHECK(renju_foul_after_move(&board, coord("H8")) == RENJU_DOUBLE_THREE);
    CHECK(rules_position_result(&rules, &board) == GAME_ONGOING);
    limits.node_limit = 1;
    CHECK(ai_choose_move(&board, STONE_WHITE, &rules, &limits, NULL, &result) == AI_OK);
}

static void forced_foul_is_loss(void)
{
    Board board;
    RenjuRuleConfig config = {0, WHITE_OPEN_ANY, 0};
    RuleSet rules = rules_renju(&config);
    SearchLimits limits = ai_default_limits();
    SearchResult result;
    int row, col;
    board_init(&board, 15);
    for (row = 0; row < 15; ++row) for (col = 0; col < 15; ++col) {
        Move move = {row, col};
        if (move_equal(move, coord("H8")) || move_equal(move, coord("A1"))) continue;
        board_place(&board, move, (row + 2 * col) % 4 < 2 ? STONE_BLACK : STONE_WHITE);
    }
    for (col = 4; col <= 9; ++col) {
        Move move = {7, col};
        if (col == 7) continue;
        board_remove(&board, move);
        board_place(&board, move, STONE_BLACK);
    }
    CHECK(rules_position_result(&rules, &board) == GAME_ONGOING);
    limits.max_depth = 2;
    limits.vcf_depth = 0;
    CHECK(ai_choose_move(&board, STONE_WHITE, &rules, &limits, NULL, &result) == AI_OK);
    CHECK(move_equal(result.move, coord("A1")));
    CHECK(result.score > 1000000);
    board_place(&board, result.move, STONE_WHITE);
    CHECK(!rules_is_legal(&rules, &board, coord("H8"), STONE_BLACK));
    CHECK(rules_no_moves_result(&rules, &board, STONE_BLACK) == GAME_WHITE_WIN);
    CHECK(ai_choose_move(&board, STONE_BLACK, &rules, &limits, NULL, &result) == AI_NO_MOVE);
}

static void vcf_budget(void)
{
    Board board, before;
    RuleSet rules = rules_renju(NULL);
    SearchLimits limits = ai_default_limits();
    VcfResult result;
    board_init(&board, 15);
    stones(&board, "F8 G8 I8 H6 H7", STONE_BLACK);
    stones(&board, "E8 A1 C1 O15 M15", STONE_WHITE);
    before = board;
    CHECK(ai_find_vcf(&board, STONE_BLACK, &rules, &limits, &result) == AI_OK);
    CHECK(result.status == VCF_WIN && result.length >= 5);
    CHECK(memcmp(&board, &before, sizeof(board)) == 0);
    limits.vcf_depth = 1;
    CHECK(ai_find_vcf(&board, STONE_BLACK, &rules, &limits, &result) == AI_OK);
    CHECK(result.status == VCF_UNKNOWN && result.length == 0);
    limits.vcf_depth = 8;
    limits.node_limit = 1;
    CHECK(ai_find_vcf(&board, STONE_BLACK, &rules, &limits, &result) == AI_OK);
    CHECK(result.status == VCF_UNKNOWN && result.nodes == 1 && result.length == 0);
    CHECK(memcmp(&board, &before, sizeof(board)) == 0);
}

int main(void)
{
    shapes();
    game_and_opening();
    test_full_board_counts_for_white();
    test_last_stone_five_beats_full_board();
    search_contract();
    forced_foul_is_loss();
    vcf_budget();
    puts("course rules passed");
    return 0;
}
