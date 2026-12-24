#include "gomoku/ai.h"
#include "gomoku/line_rules.h"
#include "gomoku/renju_rules.h"
#include "external_book.h"
#include "position.h"
#include "transposition.h"
#include "search_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
static Move at(int r, int c) { Move m = {r,c}; return m; }
static unsigned random_state = 7927;
static unsigned random_next(void) { random_state = random_state * 1664525u + 1013904223u; return random_state; }

static void check_position(SearchPosition *position)
{
    SearchPosition reference;
    SearchResult stats = {0};
    Move cached[GOMOKU_MAX_CELLS], plain[GOMOKU_MAX_CELLS];
    int side, row, col;
    CHECK(position->hash == position_full_hash(&position->board));
    position_init(&reference, &position->board, position->rules, &position->weights, 0, 0, &stats);
    for (side = STONE_BLACK; side <= STONE_WHITE; ++side) {
        int count = position_wins(position, (Stone)side, cached);
        CHECK(count == position_wins(&reference, (Stone)side, plain));
        CHECK(memcmp(cached, plain, (size_t)count * sizeof(Move)) == 0);
        CHECK(position_evaluate(position, (Stone)side) == position_evaluate(&reference, (Stone)side));
    }
    for (row = 0; row < position->board.size; ++row)
        for (col = 0; col < position->board.size; ++col)
            CHECK(position_nearby(position, at(row,col)) == position_nearby(&reference, at(row,col)));
}

static void test_incremental(void)
{
    int rule, size;
    for (rule = 0; rule < 2; ++rule) for (size = 5; size <= 19; size += 7) {
        SearchPosition position;
        PositionUndo history[80];
        SearchResult stats = {0};
        EvaluationWeights weights = evaluation_default_weights();
        Board board;
        int ply, count = size * size < 80 ? size * size : 80;
        board_init(&board, size);
        position_init(&position, &board, rule ? rules_exact_five() : rules_freestyle(), &weights, 1, 1, &stats);
        for (ply = 0; ply < count; ++ply) {
            Move move;
            do { unsigned index = random_next() % (unsigned)(size * size); move = at((int)index / size, (int)index % size); }
            while (board_at(&position.board, move) != STONE_EMPTY);
            position_make(&position, move, ply % 2 ? STONE_WHITE : STONE_BLACK, &history[ply]);
            check_position(&position);
        }
        while (count) { position_unmake(&position, &history[--count]); check_position(&position); }
        CHECK(memcmp(&position.board, &board, sizeof(board)) == 0);
    }
}

static void test_transposition(void)
{
    TranspositionTable table;
    TTEntry entry;
    tt_init(&table, 1);
    CHECK(table.count > 0);
    tt_store(&table, 123, 4, 2, 5, AI_MATE_SCORE - 8, TT_EXACT, at(3,4));
    CHECK(tt_probe(&table, 123, &entry) && entry.depth == 4 && entry.extensions == 2);
    CHECK(tt_score(&entry, 2) == AI_MATE_SCORE - 5);
    CHECK(!tt_probe(&table, 123 + table.count, &entry));
    tt_store(&table, 123, 4, 1, 5, -AI_MATE_SCORE + 8, TT_LOWER, at(4,3));
    CHECK(tt_probe(&table, 123, &entry) && entry.bound == TT_LOWER && entry.extensions == 1);
    CHECK(tt_score(&entry, 2) == -AI_MATE_SCORE + 5);
    tt_store(&table, 123 + table.count, 5, 2, 0, 42, TT_UPPER, at(1,2));
    tt_store(&table, 123 + 2 * table.count, 6, 2, 0, 99, TT_EXACT, at(2,3));
    tt_store(&table, 123 + 3 * table.count, 7, 2, 0, 108, TT_EXACT, at(3,2));
    /* 4-slot 64-byte bucket keeps all four colliding keys simultaneously. */
    CHECK(tt_probe(&table, 123, &entry));
    CHECK(tt_probe(&table, 123 + table.count, &entry) && entry.score == 42);
    CHECK(tt_probe(&table, 123 + 2 * table.count, &entry) && entry.score == 99);
    CHECK(tt_probe(&table, 123 + 3 * table.count, &entry) && entry.score == 108);
    /* A fifth deeper colliding key evicts the shallowest entry (depth=4, key=123). */
    tt_store(&table, 123 + 4 * table.count, 8, 2, 0, 120, TT_EXACT, at(4,4));
    CHECK(!tt_probe(&table, 123, &entry));
    CHECK(tt_probe(&table, 123 + 4 * table.count, &entry) && entry.score == 120);
    tt_destroy(&table);
}

static void test_equivalence(void)
{
    const Move moves[] = {{7,7},{8,8},{6,8},{8,6},{5,7},{9,6},{6,6},{9,8}};
    int scenario, variant, i;
    uint64_t hits = 0;
    for (scenario = 0; scenario < 4; ++scenario) {
        Board board, before;
        SearchLimits limits = ai_default_limits();
        SearchResult reference, result;
        limits.max_depth = 4;
        limits.max_candidates = 10;
        limits.vcf_depth = 0;
        limits.tt_mb = 0;
        limits.use_ordering = 0;
        limits.use_incremental = 0;
        board_init(&board, 15);
        for (i = 0; i < scenario * 2 + 2; ++i) CHECK(board_place(&board, moves[i], i % 2 ? STONE_WHITE : STONE_BLACK));
        before = board;
        CHECK(ai_choose_move(&board, STONE_BLACK, rules_freestyle(), &limits, NULL, &reference) == AI_OK);
        for (variant = 0; variant < 4; ++variant) {
            limits.tt_mb = variant & 1 ? 1 : 0;
            limits.use_incremental = variant & 2 ? 1 : 0;
            limits.use_ordering = variant == 3;
            CHECK(ai_choose_move(&board, STONE_BLACK, rules_freestyle(), &limits, NULL, &result) == AI_OK);
            CHECK(result.score == reference.score);
            CHECK(result.completed_depth == reference.completed_depth);
            CHECK(memcmp(&board, &before, sizeof(board)) == 0);
            hits += result.tt_hits;
        }
    }
    CHECK(hits > 0);
}

static int immediate(Board *board, Stone side, const RuleSet *rules)
{
    int row, col, count = 0;
    for (row = 0; row < board->size; ++row) for (col = 0; col < board->size; ++col) {
        Move move = {row,col};
        if (!rules_is_legal(rules, board, move, side)) continue;
        board_place(board, move, side);
        count += result_winner(rules_after_move(rules, board, move)) == side;
        board_remove(board, move);
    }
    return count;
}

/* Check every possible defender response along the claimed forcing line,
 * not just the selected principal variation. Non-PV defenses must lose at once. */
static void verify_proof(Board board, Stone attacker, const RuleSet *rules, const VcfResult *proof)
{
    int ply;
    CHECK(proof->status == VCF_WIN && proof->length > 0 && proof->length % 2 == 1);
    for (ply = 0; ply < proof->length; ply += 2) {
        int row, col;
        Move attack = proof->line[ply];
        CHECK(rules_is_legal(rules, &board, attack, attacker));
        board_place(&board, attack, attacker);
        if (ply == proof->length - 1) {
            CHECK(result_winner(rules_after_move(rules, &board, attack)) == attacker);
            return;
        }
        CHECK(rules_after_move(rules, &board, attack) == GAME_ONGOING);
        CHECK(immediate(&board, attacker, rules) > 0);
        for (row = 0; row < board.size; ++row) for (col = 0; col < board.size; ++col) {
            Move defense = {row,col};
            if (!rules_is_legal(rules, &board, defense, stone_other(attacker))) continue;
            board_place(&board, defense, stone_other(attacker));
            CHECK(rules_after_move(rules, &board, defense) == GAME_ONGOING);
            if (!move_equal(defense, proof->line[ply + 1])) CHECK(immediate(&board, attacker, rules) > 0);
            board_remove(&board, defense);
        }
        CHECK(board_place(&board, proof->line[ply + 1], stone_other(attacker)));
    }
    CHECK(0);
}

static void vcf_board(Board *board)
{
    const Move black[] = {{4,2},{4,3},{4,5},{2,4},{3,4}};
    const Move white[] = {{4,1},{0,0},{0,2},{8,8},{8,6}};
    int i;
    board_init(board, 9);
    for (i = 0; i < 5; ++i) {
        board_place(board, black[i], STONE_BLACK);
        board_place(board, white[i], STONE_WHITE);
    }
}

/* Case 0 of data/diagnostics/yixin-v052.json: black to move before ply 25. */
static void load_diagnostic(Board *board)
{
    const Move black[] = {{7,7},{10,9},{6,9},{5,6},{7,6},{8,7},{7,8},{7,9},{8,9},{9,7},{6,10},{5,11}};
    const Move white[] = {{10,6},{7,5},{8,6},{4,10},{6,7},{9,8},{9,6},{7,10},{9,9},{4,9},{11,7},{8,8}};
    int i;
    board_init(board, 15);
    for (i = 0; i < 12; ++i) {
        CHECK(board_place(board, black[i], STONE_BLACK));
        CHECK(board_place(board, white[i], STONE_WHITE));
    }
}

static void load_diagnostic_after_bad_move(Board *board)
{
    load_diagnostic(board);
    CHECK(board_place(board, at(6,11), STONE_BLACK));
}

static void test_fours_survive_truncation(void)
{
    /* White's winning VCF starts with the broken four at (12,6). With a cut of
     * four candidates that move is only searched when fours are exempt. */
    Board b; SearchLimits limits = ai_default_limits(); SearchResult on, off;
    load_diagnostic_after_bad_move(&b);
    limits.max_depth = 2; limits.max_candidates = 4; limits.vcf_depth = 0; limits.verify_wins = 0;
    limits.use_window_ordering = 0;
    limits.keep_fours = 1;
    CHECK(ai_choose_move(&b, STONE_WHITE, rules_freestyle(), &limits, NULL, &on) == AI_OK);
    limits.keep_fours = 0;
    CHECK(ai_choose_move(&b, STONE_WHITE, rules_freestyle(), &limits, NULL, &off) == AI_OK);
    CHECK(on.kept_fours > 0);
    CHECK(off.kept_fours == 0);
    limits.keep_fours = 2;
    CHECK(ai_choose_move(&b, STONE_WHITE, rules_freestyle(), &limits, NULL, &on) == AI_INVALID_ARGUMENT);
}

static void test_verification_edge_cases(void)
{
    Board b; SearchLimits limits = ai_default_limits(); SearchResult r; Move only = at(7,4);
    TranspositionTable table;
    /* Black has a four with one completion point: the search must return that block. */
    board_init(&b, 15);
    board_place(&b, at(7,0), STONE_BLACK); board_place(&b, at(7,1), STONE_BLACK);
    board_place(&b, at(7,2), STONE_BLACK); board_place(&b, at(7,3), STONE_BLACK);
    board_place(&b, at(9,0), STONE_WHITE); board_place(&b, at(9,2), STONE_WHITE);
    board_place(&b, at(11,4), STONE_WHITE); board_place(&b, at(11,6), STONE_WHITE);
    limits.max_depth = 4;
    CHECK(ai_choose_move(&b, STONE_WHITE, rules_freestyle(), &limits, NULL, &r) == AI_OK);
    CHECK(move_equal(r.move, only));
    CHECK(rules_is_legal(rules_freestyle(), &b, r.move, STONE_WHITE));
    CHECK(r.score < AI_MATE_SCORE / 2);
    CHECK(r.verify_rejections == 0);
    /* A one-candidate search claims wins it cannot justify; whatever is
     * rejected, a legal move comes back and the rejection count is bounded. */
    load_diagnostic(&b);
    limits = ai_default_limits();
    limits.max_depth = 8; limits.max_candidates = 1; limits.use_window_ordering = 0; limits.keep_fours = 0;
    CHECK(ai_choose_move(&b, STONE_BLACK, rules_freestyle(), &limits, NULL, &r) == AI_OK);
    CHECK(rules_is_legal(rules_freestyle(), &b, r.move, STONE_BLACK));
    CHECK(r.verify_rejections <= 4);
    limits.verify_wins = 2;
    CHECK(ai_choose_move(&b, STONE_BLACK, rules_freestyle(), &limits, NULL, &r) == AI_INVALID_ARGUMENT);
    /* An immediate win needs no verification. */
    board_init(&b, 15);
    board_place(&b, at(7,0), STONE_BLACK); board_place(&b, at(7,1), STONE_BLACK);
    board_place(&b, at(7,2), STONE_BLACK); board_place(&b, at(7,3), STONE_BLACK);
    limits = ai_default_limits();
    CHECK(ai_choose_move(&b, STONE_BLACK, rules_freestyle(), &limits, NULL, &r) == AI_OK);
    CHECK(move_equal(r.move, only) && r.score > AI_MATE_SCORE / 2 && r.verify_rejections == 0);
    tt_init(&table, 1);
    tt_store(&table, 77, 3, 0, 0, 5, TT_EXACT, at(1,1));
    {
        TTEntry probe_e;
        CHECK(tt_probe(&table, 77, &probe_e));
        tt_clear(&table);
        CHECK(!tt_probe(&table, 77, &probe_e) && table.count > 0);
    }
    tt_destroy(&table);
}

static void test_vcf(void)
{
    Board board, before;
    SearchLimits limits = ai_default_limits();
    VcfResult proof;
    SearchResult move;
    RuleSet generic = *rules_freestyle();
    int rule;
    vcf_board(&board);
    before = board;
    limits.vcf_depth = 5;
    limits.vcf_nodes = 1000;
    for (rule = 0; rule < 2; ++rule) {
        const RuleSet *rules = rule ? rules_exact_five() : rules_freestyle();
        CHECK(ai_find_vcf(&board, STONE_BLACK, rules, &limits, &proof) == AI_OK);
        CHECK(proof.status == VCF_WIN && proof.length >= 5);
        verify_proof(board, STONE_BLACK, rules, &proof);
        CHECK(memcmp(&board, &before, sizeof(board)) == 0);
    }
    CHECK(ai_choose_move(&board, STONE_BLACK, rules_freestyle(), &limits, NULL, &move) == AI_OK);
    CHECK(move.stop == AI_STOP_VCF && move.pv_length >= 5);
    CHECK(move.nodes == move.vcf_nodes);
    limits.vcf_depth = 1;
    CHECK(ai_find_vcf(&board, STONE_BLACK, rules_freestyle(), &limits, &proof) == AI_OK);
    CHECK(proof.status == VCF_UNKNOWN && proof.length == 0);
    limits.vcf_depth = 5;
    limits.node_limit = 1;
    CHECK(ai_find_vcf(&board, STONE_BLACK, rules_freestyle(), &limits, &proof) == AI_OK);
    CHECK(proof.status == VCF_UNKNOWN && proof.nodes == 1);
    limits.node_limit = 0;
    generic.capabilities = 0;
    CHECK(ai_find_vcf(&board, STONE_BLACK, &generic, &limits, &proof) == AI_OK);
    CHECK(proof.status == VCF_UNSUPPORTED);
    board_init(&board, 9);
    board_place(&board, at(4,2), STONE_BLACK);
    board_place(&board, at(4,3), STONE_BLACK);
    board_place(&board, at(4,5), STONE_BLACK);
    for (rule = 0; rule < 4; ++rule) board_place(&board, at(0,rule), STONE_WHITE);
    CHECK(ai_find_vcf(&board, STONE_BLACK, rules_freestyle(), &limits, &proof) == AI_OK);
    CHECK(proof.status == VCF_NOT_FOUND); /* Opponent wins first: attack is invalid. */
}

/* The network replaces the evaluation and the ordering only: wins, blocks
 * and forbidden points are still decided by the rules. */
static void test_network_search(void)
{
    RenjuRuleConfig config = {1, WHITE_OPEN_ANY, 0};
    RuleSet course = rules_renju(&config);
    SearchLimits limits = ai_default_limits();
    SearchResult result, classic;
    SearchPosition position;
    PositionUndo undo;
    SearchResult stats = {0};
    EvaluationWeights weights = evaluation_default_weights();
    Board board;
    int i, game;
    limits.max_depth = 4;
    limits.use_nn = 2;
    board_init(&board, 15);
    board_place(&board, at(7,7), STONE_BLACK);
    CHECK(ai_choose_move(&board, STONE_WHITE, &course, &limits, NULL, &result) == AI_INVALID_ARGUMENT);
    limits.use_nn = 1;

    /* Own five: take it, and report a winning score. */
    board_init(&board, 15);
    for (i = 0; i < 4; ++i) {
        board_place(&board, at(7,5+i), STONE_WHITE);
        board_place(&board, at(3+2*i,1), STONE_BLACK);
    }
    board_place(&board, at(7,4), STONE_BLACK);
    CHECK(ai_choose_move(&board, STONE_WHITE, &course, &limits, NULL, &result) == AI_OK);
    CHECK(move_equal(result.move, at(7,9)));
    CHECK(result.score > AI_MATE_SCORE / 2);
    /* The same shape seen by the opponent: block it. */
    board_place(&board, at(12,12), STONE_WHITE);
    CHECK(ai_choose_move(&board, STONE_BLACK, &course, &limits, NULL, &result) == AI_OK);
    CHECK(move_equal(result.move, at(7,9)));

    /* H8 is a double three for black (G8 J8 H7 H9): never played. */
    board_init(&board, 15);
    board_place(&board, at(7,6), STONE_BLACK); board_place(&board, at(7,9), STONE_BLACK);
    board_place(&board, at(6,7), STONE_BLACK); board_place(&board, at(8,7), STONE_BLACK);
    board_place(&board, at(1,1), STONE_WHITE); board_place(&board, at(1,13), STONE_WHITE);
    board_place(&board, at(13,1), STONE_WHITE); board_place(&board, at(13,13), STONE_WHITE);
    CHECK(!rules_is_legal(&course, &board, at(7,7), STONE_BLACK));
    CHECK(ai_choose_move(&board, STONE_BLACK, &course, &limits, NULL, &result) == AI_OK);
    CHECK(rules_is_legal(&course, &board, result.move, STONE_BLACK));

    /* Random course games: every chosen move is legal, scores stay below mate
     * level unless the search proved something, other sizes work. */
    for (game = 0; game < 6; ++game) {
        const RuleSet *rules = game < 4 ? &course : rules_freestyle();
        int size = game < 4 ? 15 : game == 4 ? 9 : 19;
        Stone side = STONE_BLACK;
        board_init(&board, size);
        limits.max_depth = 2;
        for (i = 0; i < 30; ++i) {
            if (rules_position_result(rules, &board) != GAME_ONGOING) break;
            CHECK(ai_choose_move(&board, side, rules, &limits, NULL, &result) == AI_OK);
            CHECK(rules_is_legal(rules, &board, result.move, side));
            CHECK(result.score <= AI_MATE_SCORE && result.score >= -AI_MATE_SCORE);
            board_place(&board, result.move, side);
            if (rules_after_move(rules, &board, result.move) != GAME_ONGOING) break;
            side = stone_other(side);
        }
    }

    /* The switch is off by default and then nothing changes. */
    limits = ai_default_limits();
    CHECK(limits.use_nn == 0);
    limits.max_depth = 4;
    board_init(&board, 15);
    board_place(&board, at(7,7), STONE_BLACK); board_place(&board, at(8,8), STONE_WHITE);
    board_place(&board, at(7,9), STONE_BLACK);
    CHECK(ai_choose_move(&board, STONE_WHITE, &course, &limits, NULL, &classic) == AI_OK);
    CHECK(classic.line_updates > 0);
    limits.use_nn = 1;
    CHECK(ai_choose_move(&board, STONE_WHITE, &course, &limits, NULL, &result) == AI_OK);

    /* Make and unmake keep the network state equal to a fresh one. */
    position_init(&position, &board, &course, &weights, 1, 1, &stats);
    position_enable_nn(&position);
    i = position_evaluate(&position, STONE_WHITE);
    /* Lightweight VCT make/unmake must restore full NN state bit-for-bit. */
    {
        PositionUndo u1, u2;
        position_make_vct(&position, at(6, 8), STONE_WHITE, &u1);
        position_make_vct(&position, at(8, 7), STONE_BLACK, &u2);
        position_unmake_vct(&position, &u2);
        position_unmake_vct(&position, &u1);
        CHECK(position_evaluate(&position, STONE_WHITE) == i);
        CHECK(position.hash == position_full_hash(&position.board));
    }
    position_make(&position, at(6,8), STONE_WHITE, &undo);
    {
        SearchPosition fresh;
        position_init(&fresh, &position.board, &course, &weights, 1, 1, &stats);
        position_enable_nn(&fresh);
        CHECK(position_evaluate(&position, STONE_BLACK) == position_evaluate(&fresh, STONE_BLACK));
        CHECK(position_move_order(&position, at(6,6), STONE_BLACK) == position_move_order(&fresh, at(6,6), STONE_BLACK));
    }
    position_unmake(&position, &undo);
    CHECK(position_evaluate(&position, STONE_WHITE) == i);
}

/* Does the opponent of side have a forcing win after side plays move? */
static int loses_to_forcing(const Board *board, Move move, Stone side, const RuleSet *rules)
{
    SearchLimits limits = ai_default_limits();
    SearchPosition position;
    SearchResult stats;
    SearchBudget budget;
    EvaluationWeights weights = evaluation_default_weights();
    VcfResult proof;
    Board after = *board;
    CHECK(board_place(&after, move, side));
    memset(&stats, 0, sizeof(stats));
    memset(&budget, 0, sizeof(budget));
    budget.limits = &limits;
    budget.stats = &stats;
    position_init(&position, &after, rules, &weights, 1, 1, &stats);
    position.window_ordering = 1;
    vct_search(&position, stone_other(side), &budget, 8, 200000, 0, &proof);
    return proof.status == VCF_WIN;
}

static void test_forcing_search_at_the_root(void)
{
    SearchLimits limits = ai_default_limits();
    SearchResult r;
    Board board;
    int i;
    CHECK(limits.vct_depth == 0 && limits.vct_nodes > 0);
    /* White threatens a double three at (7,7); it has no four anywhere. */
    board_init(&board, 15);
    board_place(&board, at(7,5), STONE_WHITE); board_place(&board, at(7,6), STONE_WHITE);
    board_place(&board, at(5,7), STONE_WHITE); board_place(&board, at(6,7), STONE_WHITE);
    board_place(&board, at(0,0), STONE_BLACK); board_place(&board, at(0,14), STONE_BLACK);
    board_place(&board, at(14,0), STONE_BLACK); board_place(&board, at(14,14), STONE_BLACK);
    limits.max_depth = 2;
    limits.vct_depth = 13;
    CHECK(ai_choose_move(&board, STONE_WHITE, rules_freestyle(), &limits, NULL, &r) == AI_INVALID_ARGUMENT);
    /* Attack: the forcing win is found before the ordinary search starts. */
    limits.vct_depth = 6;
    CHECK(ai_choose_move(&board, STONE_WHITE, rules_freestyle(), &limits, NULL, &r) == AI_OK);
    CHECK(move_equal(r.move, at(7,7)));
    CHECK(r.stop == AI_STOP_VCF && r.score > AI_MATE_SCORE / 2 && r.vct_nodes > 0);
    limits.vct_depth = 0;
    CHECK(ai_choose_move(&board, STONE_WHITE, rules_freestyle(), &limits, NULL, &r) == AI_OK);
    CHECK(r.stop != AI_STOP_VCF && r.vct_nodes == 0 && r.vct_rejections == 0);
    /* Defence: whatever black plays must not leave white a forcing win.
     * Two more black stones take away white's diagonals, so that stopping
     * the double three is enough. */
    board_place(&board, at(6,6), STONE_BLACK); board_place(&board, at(5,8), STONE_BLACK);
    limits.vct_depth = 6;
    for (i = 1; i <= 4; ++i) {
        limits.max_depth = i;
        CHECK(ai_choose_move(&board, STONE_BLACK, rules_freestyle(), &limits, NULL, &r) == AI_OK);
        CHECK(rules_is_legal(rules_freestyle(), &board, r.move, STONE_BLACK));
        CHECK(!loses_to_forcing(&board, r.move, STONE_BLACK, rules_freestyle()));
    }
    /* Nothing holds: two separate double threes. A legal move still comes back. */
    board_place(&board, at(11,9), STONE_WHITE); board_place(&board, at(11,10), STONE_WHITE);
    board_place(&board, at(9,11), STONE_WHITE); board_place(&board, at(10,11), STONE_WHITE);
    board_place(&board, at(0,2), STONE_BLACK); board_place(&board, at(2,14), STONE_BLACK);
    board_place(&board, at(14,12), STONE_BLACK); board_place(&board, at(12,0), STONE_BLACK);
    limits.max_depth = 3;
    CHECK(ai_choose_move(&board, STONE_BLACK, rules_freestyle(), &limits, NULL, &r) == AI_OK);
    CHECK(rules_is_legal(rules_freestyle(), &board, r.move, STONE_BLACK));
    CHECK(r.vct_rejections >= 1);
    /* A node budget still bounds everything. */
    limits.node_limit = 200;
    CHECK(ai_choose_move(&board, STONE_BLACK, rules_freestyle(), &limits, NULL, &r) == AI_OK);
    CHECK(r.nodes <= 200);
    CHECK(rules_is_legal(rules_freestyle(), &board, r.move, STONE_BLACK));
}

static void test_modern_search(void)
{
    RenjuRuleConfig config = {1, WHITE_OPEN_ANY, 0};
    RuleSet course = rules_renju(&config);
    SearchLimits limits = ai_default_limits();
    SearchResult r1, r2;
    Board board;
    int i;
    board_init(&board, 15);
    board_place(&board, at(7,7), STONE_BLACK);
    board_place(&board, at(8,8), STONE_WHITE);
    board_place(&board, at(7,8), STONE_BLACK);
    board_place(&board, at(6,7), STONE_WHITE);
    limits.use_modern_search = 2;
    CHECK(ai_choose_move(&board, STONE_BLACK, &course, &limits, NULL, &r1) == AI_INVALID_ARGUMENT);
    limits.use_modern_search = 1;
    limits.use_nn = 1;
    limits.max_depth = 8;
    limits.tt_mb = 4;
    CHECK(ai_choose_move(&board, STONE_BLACK, &course, &limits, NULL, &r1) == AI_OK);
    CHECK(rules_is_legal(&course, &board, r1.move, STONE_BLACK));
    CHECK(r1.completed_depth == 8 && r1.tt_bytes > 0);
    /* Second move reuses the persistent TT and stays legal across turns. */
    board_place(&board, r1.move, STONE_BLACK);
    CHECK(ai_choose_move(&board, STONE_WHITE, &course, &limits, NULL, &r2) == AI_OK);
    CHECK(rules_is_legal(&course, &board, r2.move, STONE_WHITE));
    CHECK(r2.completed_depth == 8 && r2.tt_hits > 0);
    /* Immediate win and forced block still work with modern search enabled. */
    board_init(&board, 15);
    for (i = 0; i < 4; ++i) {
        board_place(&board, at(7, 5 + i), STONE_WHITE);
        board_place(&board, at(3 + 2 * i, 1), STONE_BLACK);
    }
    board_place(&board, at(7, 4), STONE_BLACK);
    CHECK(ai_choose_move(&board, STONE_WHITE, &course, &limits, NULL, &r1) == AI_OK);
    CHECK(move_equal(r1.move, at(7, 9)) && r1.score > AI_MATE_SCORE / 2);
    board_place(&board, at(12, 12), STONE_WHITE);
    CHECK(ai_choose_move(&board, STONE_BLACK, &course, &limits, NULL, &r2) == AI_OK);
    CHECK(move_equal(r2.move, at(7, 9)));
    /* Lazy SMP multi-threaded search (4 threads) runs cleanly and returns a legal move. */
    board_init(&board, 15);
    board_place(&board, at(7,7), STONE_BLACK);
    board_place(&board, at(8,8), STONE_WHITE);
    board_place(&board, at(7,8), STONE_BLACK);
    board_place(&board, at(6,7), STONE_WHITE);
    board_place(&board, at(8,7), STONE_BLACK);
    board_place(&board, at(6,8), STONE_WHITE);
    limits.threads = 4;
    limits.max_depth = 8;
    limits.tt_mb = 8;
    CHECK(ai_choose_move(&board, STONE_BLACK, &course, &limits, NULL, &r1) == AI_OK);
    CHECK(rules_is_legal(&course, &board, r1.move, STONE_BLACK));
    CHECK(r1.completed_depth == 8 && r1.nodes > 0);
    limits.threads = 17;
    CHECK(ai_choose_move(&board, STONE_BLACK, &course, &limits, NULL, &r1) == AI_INVALID_ARGUMENT);
}

static uint64_t test_book_mix(uint64_t value)
{
    value += UINT64_C(0x9e3779b97f4a7c15);
    value = (value ^ (value >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    value = (value ^ (value >> 27)) * UINT64_C(0x94d049bb133111eb);
    return value ^ (value >> 31);
}

static void test_book_d4_apply(int t, int row, int col, int *out_r, int *out_c)
{
    int r = row, c = (t >= 4) ? (14 - col) : col;
    int k;
    for (k = 0; k < (t & 3); ++k) { int nr = c, nc = 14 - r; r = nr; c = nc; }
    *out_r = r;
    *out_c = c;
}

static uint64_t test_book_canon(const Board *board, Stone side, int mr, int mc,
                                unsigned char *out_r, unsigned char *out_c)
{
    int t, best_t = 0, cr = mr, cc = mc;
    uint64_t best_key = UINT64_C(0xffffffffffffffff);
    uint64_t base_hash = test_book_mix(UINT64_C(15)) ^
                         test_book_mix(UINT64_C(0xb1ac0000) + (uint64_t)side);
    for (t = 0; t < 8; ++t) {
        uint64_t h = base_hash;
        int r, c;
        for (r = 0; r < 15; ++r) {
            for (c = 0; c < 15; ++c) {
                Stone st = board->cells[r][c];
                if (st != STONE_EMPTY) {
                    int nr, nc;
                    test_book_d4_apply(t, r, c, &nr, &nc);
                    h ^= test_book_mix((uint64_t)(nr * 15 + nc) * UINT64_C(2) +
                                       (uint64_t)st + UINT64_C(0x57355a51));
                }
            }
        }
        if (t == 0 || h < best_key) {
            best_key = h;
            best_t = t;
        }
    }
    test_book_d4_apply(best_t, mr, mc, &cr, &cc);
    *out_r = (unsigned char)cr;
    *out_c = (unsigned char)cc;
    return best_key;
}

static void write_le32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
    p[2] = (unsigned char)((v >> 16) & 0xffu);
    p[3] = (unsigned char)((v >> 24) & 0xffu);
}

static void write_le64(unsigned char *p, uint64_t v)
{
    write_le32(p, (uint32_t)(v & 0xffffffffu));
    write_le32(p + 4, (uint32_t)(v >> 32));
}

static void test_opening_book(void)
{
    const char *tmp_path = "test_tmp_book.gbook";
    RuleSet course = rules_renju(NULL);
    Board b0, b1, b2;
    Move m1, m2;
    struct { uint64_t key; unsigned char r, c, ply; } recs[2];
    unsigned char hdr[24] = {0};
    unsigned char rec_buf[16];
    FILE *fp;
    int i;

    /* Without loading an external .gbook, no opening book is active. */
    CHECK(ai_opening_book_entries() == 0);
    board_init(&b0, 15);
    CHECK(!external_book_lookup(&b0, STONE_BLACK, &course, &m1));

    /* Build a minimal sorted GBK1 book covering empty board and a 3-stone opening. */
    recs[0].key = test_book_canon(&b0, STONE_BLACK, 7, 7, &recs[0].r, &recs[0].c);
    recs[0].ply = 0;

    board_init(&b1, 15);
    board_place(&b1, at(7, 7), STONE_BLACK);
    board_place(&b1, at(6, 7), STONE_WHITE);
    board_place(&b1, at(6, 8), STONE_BLACK);
    recs[1].key = test_book_canon(&b1, STONE_WHITE, 8, 6, &recs[1].r, &recs[1].c);
    recs[1].ply = 3;

    if (recs[0].key > recs[1].key) {
        uint64_t tk = recs[0].key; unsigned char tr = recs[0].r, tc = recs[0].c, tp = recs[0].ply;
        recs[0] = recs[1];
        recs[1].key = tk; recs[1].r = tr; recs[1].c = tc; recs[1].ply = tp;
    }

    memcpy(hdr, "GBK1", 4);
    write_le32(hdr + 4, 1u);
    write_le32(hdr + 8, 10u);
    write_le64(hdr + 16, 2u);

    fp = fopen(tmp_path, "wb");
    CHECK(fp != NULL);
    CHECK(fwrite(hdr, 1, sizeof(hdr), fp) == sizeof(hdr));
    for (i = 0; i < 2; ++i) {
        memset(rec_buf, 0, sizeof(rec_buf));
        write_le64(rec_buf, recs[i].key);
        rec_buf[8] = recs[i].r;
        rec_buf[9] = recs[i].c;
        rec_buf[11] = recs[i].ply;
        CHECK(fwrite(rec_buf, 1, sizeof(rec_buf), fp) == sizeof(rec_buf));
    }
    fclose(fp);

    CHECK(ai_load_opening_book(tmp_path) == 1);
    CHECK(ai_opening_book_entries() == 2);

    /* Empty board -> centre H8 (7, 7). */
    CHECK(external_book_lookup(&b0, STONE_BLACK, &course, &m1));
    CHECK(move_equal(m1, at(7, 7)));

    /* Classic Renju 3-stone opening + 90-deg rotation must both match legally and symmetrically. */
    CHECK(external_book_lookup(&b1, STONE_WHITE, &course, &m1));
    CHECK(rules_is_legal(&course, &b1, m1, STONE_WHITE));
    CHECK(move_equal(m1, at(8, 6)));

    board_init(&b2, 15);
    board_place(&b2, at(7, 7), STONE_BLACK);
    board_place(&b2, at(7, 8), STONE_WHITE);
    board_place(&b2, at(8, 8), STONE_BLACK);
    CHECK(external_book_lookup(&b2, STONE_WHITE, &course, &m2));
    CHECK(rules_is_legal(&course, &b2, m2, STONE_WHITE));
    CHECK(m2.row == m1.col && m2.col == 14 - m1.row);

    /* Unload book so subsequent tests run clean without book interference. */
    CHECK(ai_load_opening_book(NULL) == 0);
    CHECK(ai_opening_book_entries() == 0);
    remove(tmp_path);
}

int main(void)
{
    test_opening_book();
    test_modern_search();
    test_forcing_search_at_the_root();
    test_network_search();
    test_incremental();
    test_transposition();
    test_equivalence();
    test_fours_survive_truncation();
    test_verification_edge_cases();
    test_vcf();
    puts("PASS: incremental state/hash, TT bounds/collisions, search equivalence, VCF proofs/counterplay/budgets");
    return 0;
}
