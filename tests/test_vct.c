/* Forcing search with fours and open threes. */
#include "gomoku/ai.h"
#include "gomoku/line_rules.h"
#include "gomoku/renju_rules.h"
#include "search_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
static Move at(int r, int c) { Move m = {r,c}; return m; }

typedef struct { int row, col; Stone side; } Placed;

static void setup(Board *board, const Placed *stones, int count)
{
    int i;
    CHECK(board_init(board, 15));
    for (i = 0; i < count; ++i) CHECK(board_place(board, at(stones[i].row, stones[i].col), stones[i].side));
}

static VcfResult solve(const Board *board, Stone side, const RuleSet *rules, int depth, uint64_t cap, int fours_only)
{
    SearchLimits limits = ai_default_limits();
    SearchPosition position;
    SearchResult stats;
    SearchBudget budget;
    EvaluationWeights weights = evaluation_default_weights();
    VcfResult result;
    Move before[GOMOKU_MAX_CELLS], after[GOMOKU_MAX_CELLS];
    uint64_t hash;
    int color, count;
    memset(&stats, 0, sizeof(stats));
    memset(&budget, 0, sizeof(budget));
    budget.limits = &limits;
    budget.stats = &stats;
    position_init(&position, board, rules, &weights, 1, 1, &stats);
    position.window_ordering = 1;
    hash = position.hash;
    if (fours_only) vcf_search(&position, side, &budget, depth, cap, 0, &result);
    else vct_search(&position, side, &budget, depth, cap, 0, &result);
    /* The search must leave the position exactly as it found it. */
    CHECK(memcmp(&position.board, board, sizeof(*board)) == 0);
    CHECK(position.hash == hash);
    for (color = STONE_BLACK; color <= STONE_WHITE; ++color) {
        SearchPosition fresh;
        position_init(&fresh, board, rules, &weights, 1, 1, &stats);
        count = position_wins(&position, (Stone)color, after);
        CHECK(count == position_wins(&fresh, (Stone)color, before));
        CHECK(memcmp(before, after, (size_t)count * sizeof(Move)) == 0);
    }
    CHECK(!budget.aborted);
    return result;
}

/* Every move of the line is legal and the last one wins for the attacker. */
static void check_line(const Board *start, Stone side, const RuleSet *rules, const VcfResult *proof)
{
    Board board = *start;
    Stone mover = side;
    int i;
    CHECK(proof->length >= 1 && proof->length % 2 == 1 && proof->length <= AI_MAX_PV);
    for (i = 0; i < proof->length; ++i) {
        GameResult outcome;
        CHECK(rules_is_legal(rules, &board, proof->line[i], mover));
        CHECK(board_place(&board, proof->line[i], mover));
        outcome = rules_after_move(rules, &board, proof->line[i]);
        if (i + 1 < proof->length) CHECK(outcome == GAME_ONGOING);
        else CHECK(outcome == (side == STONE_BLACK ? GAME_BLACK_WIN : GAME_WHITE_WIN));
        mover = stone_other(mover);
    }
}

static void test_open_three_shape(void)
{
    Board board;
    board_init(&board, 15);
    board_place(&board, at(7,5), STONE_WHITE); board_place(&board, at(7,6), STONE_WHITE);
    CHECK(evaluate_creates_open_three(&board, at(7,7), STONE_WHITE));   /* .OO_. */
    CHECK(evaluate_creates_open_three(&board, at(7,4), STONE_WHITE));   /* ._OO. */
    CHECK(evaluate_creates_open_three(&board, at(7,8), STONE_WHITE));   /* .OO._. jump three */
    CHECK(!evaluate_creates_open_three(&board, at(7,9), STONE_WHITE));  /* too far apart */
    CHECK(!evaluate_creates_open_three(&board, at(7,7), STONE_BLACK));
    CHECK(!evaluate_creates_open_three(&board, at(7,6), STONE_WHITE));  /* occupied */
    CHECK(!evaluate_creates_open_three(&board, at(8,7), STONE_WHITE));
    board_place(&board, at(7,4), STONE_BLACK);                          /* XOO_.. one end closed */
    CHECK(!evaluate_creates_open_three(&board, at(7,7), STONE_WHITE));
    board_init(&board, 15);
    board_place(&board, at(7,5), STONE_WHITE); board_place(&board, at(7,7), STONE_WHITE);
    CHECK(evaluate_creates_open_three(&board, at(7,6), STONE_WHITE));   /* .O_O. */
    CHECK(evaluate_creates_open_three(&board, at(7,8), STONE_WHITE));   /* .O.O_. */
    board_init(&board, 15);
    board_place(&board, at(0,0), STONE_WHITE); board_place(&board, at(0,1), STONE_WHITE);
    CHECK(!evaluate_creates_open_three(&board, at(0,2), STONE_WHITE));  /* against the edge */
    board_init(&board, 15);
    board_place(&board, at(3,3), STONE_BLACK); board_place(&board, at(4,4), STONE_BLACK);
    CHECK(evaluate_creates_open_three(&board, at(5,5), STONE_BLACK));   /* diagonal */
}

static const Placed double_three[] = {
    {7,5,STONE_WHITE}, {7,6,STONE_WHITE}, {5,7,STONE_WHITE}, {6,7,STONE_WHITE},
    {0,0,STONE_BLACK}, {0,14,STONE_BLACK}, {14,0,STONE_BLACK}, {14,14,STONE_BLACK}};

static void test_double_three(void)
{
    Board board;
    VcfResult proof;
    setup(&board, double_three, 8);
    proof = solve(&board, STONE_WHITE, rules_freestyle(), 4, 100000, 0);
    CHECK(proof.status == VCF_WIN);
    CHECK(move_equal(proof.line[0], at(7,7)));
    check_line(&board, STONE_WHITE, rules_freestyle(), &proof);
    CHECK(solve(&board, STONE_WHITE, rules_freestyle(), 8, 100000, 1).status == VCF_NOT_FOUND); /* no fours at all */
    /* The defender cannot find such a win for itself. */
    CHECK(solve(&board, STONE_BLACK, rules_freestyle(), 4, 100000, 0).status == VCF_NOT_FOUND);
    /* Budgets and switches. */
    CHECK(solve(&board, STONE_WHITE, rules_freestyle(), 4, 1, 0).status == VCF_UNKNOWN);
    CHECK(solve(&board, STONE_WHITE, rules_freestyle(), 0, 100000, 0).status == VCF_DISABLED);
    CHECK(solve(&board, STONE_WHITE, rules_freestyle(), 1, 100000, 0).status != VCF_WIN);  /* needs three attacker moves */
}

static void test_single_three_is_not_a_win(void)
{
    static const Placed stones[] = {{7,5,STONE_WHITE}, {7,6,STONE_WHITE}, {0,0,STONE_BLACK}, {0,14,STONE_BLACK}};
    Board board;
    setup(&board, stones, 4);
    CHECK(solve(&board, STONE_WHITE, rules_freestyle(), 6, 200000, 0).status == VCF_NOT_FOUND);
}

static void test_four_three(void)
{
    static const Placed stones[] = {
        {7,4,STONE_WHITE}, {7,5,STONE_WHITE}, {7,6,STONE_WHITE}, {7,3,STONE_BLACK},
        {5,7,STONE_WHITE}, {6,7,STONE_WHITE}, {0,0,STONE_BLACK}, {0,14,STONE_BLACK}};
    Board board;
    VcfResult proof;
    setup(&board, stones, 8);
    proof = solve(&board, STONE_WHITE, rules_freestyle(), 4, 100000, 0);
    CHECK(proof.status == VCF_WIN);
    CHECK(move_equal(proof.line[0], at(7,7)));
    check_line(&board, STONE_WHITE, rules_freestyle(), &proof);
}

static void test_defender_counter_threats(void)
{
    Placed stones[11];
    Board board;
    memcpy(stones, double_three, sizeof(double_three));
    /* An open three of the defender: it answers with an open four and wins the race. */
    stones[8].row = 11; stones[8].col = 3; stones[8].side = STONE_BLACK;
    stones[9].row = 11; stones[9].col = 4; stones[9].side = STONE_BLACK;
    stones[10].row = 11; stones[10].col = 5; stones[10].side = STONE_BLACK;
    setup(&board, stones, 11);
    CHECK(solve(&board, STONE_WHITE, rules_freestyle(), 4, 200000, 0).status == VCF_NOT_FOUND);
    /* A closed three of the defender: one counter four, blocked, and the attack goes on. */
    setup(&board, stones, 11);
    CHECK(board_place(&board, at(11,2), STONE_WHITE));
    {
        VcfResult proof = solve(&board, STONE_WHITE, rules_freestyle(), 5, 200000, 0);
        CHECK(proof.status == VCF_WIN);
        check_line(&board, STONE_WHITE, rules_freestyle(), &proof);
    }
    /* The defender already has a four: the attacker has to block and has no threat left. */
    setup(&board, stones, 11);
    CHECK(board_place(&board, at(11,6), STONE_BLACK));
    CHECK(board_place(&board, at(11,2), STONE_WHITE));
    CHECK(solve(&board, STONE_WHITE, rules_freestyle(), 4, 200000, 0).status == VCF_NOT_FOUND);
}

static void test_forbidden_double_three(void)
{
    RenjuRuleConfig config = {1, WHITE_OPEN_ANY, 0};
    RuleSet course = rules_renju(&config);
    Placed stones[8];
    Board board;
    int i;
    memcpy(stones, double_three, sizeof(double_three));
    for (i = 0; i < 8; ++i) stones[i].side = stone_other(stones[i].side);
    setup(&board, stones, 8);
    CHECK(!rules_is_legal(&course, &board, at(7,7), STONE_BLACK));
    CHECK(solve(&board, STONE_BLACK, &course, 4, 200000, 0).status == VCF_NOT_FOUND);
    CHECK(solve(&board, STONE_BLACK, rules_freestyle(), 4, 200000, 0).status == VCF_WIN);
    /* White may play the same shape under course rules. */
    setup(&board, double_three, 8);
    {
        VcfResult proof = solve(&board, STONE_WHITE, &course, 4, 200000, 0);
        CHECK(proof.status == VCF_WIN);
        check_line(&board, STONE_WHITE, &course, &proof);
    }
}

static void test_intersection_pruning_fast(void)
{
    Board board;
    VcfResult proof;
    /* Disjoint double open-three: after (7,7), the two threats share no common block,
     * so intersection pruning solves it in minimal nodes without expanding all 6 blocks. */
    setup(&board, double_three, 8);
    proof = solve(&board, STONE_WHITE, rules_freestyle(), 4, 100000, 0);
    CHECK(proof.status == VCF_WIN);
    CHECK(move_equal(proof.line[0], at(7,7)));
    CHECK(proof.nodes <= 25);
    check_line(&board, STONE_WHITE, rules_freestyle(), &proof);
}

int main(void)
{
    test_open_three_shape();
    test_double_three();
    test_single_three_is_not_a_win();
    test_four_three();
    test_defender_counter_threats();
    test_forbidden_double_three();
    test_intersection_pruning_fast();
    puts("vct tests passed");
    return 0;
}
