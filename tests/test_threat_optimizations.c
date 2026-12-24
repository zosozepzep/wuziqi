#include "gomoku/ai.h"
#include "gomoku/renju_rules.h"
#include "position.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr,"FAIL %s:%d: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
static unsigned state = 0x7513;
static unsigned next_random(void) { state = state * 1664525u + 1013904223u; return state; }

static void check_wins(SearchPosition *position)
{
    SearchPosition plain;
    SearchResult stats = {0};
    Move fast[GOMOKU_MAX_CELLS], slow[GOMOKU_MAX_CELLS];
    int side;
    position_init(&plain, &position->board, position->rules, &position->weights, 0, 0, &stats);
    CHECK(position_full_hash(&position->board) == position->hash);
    for (side = 1; side <= 2; ++side) {
        int count = position_wins(position, (Stone)side, fast);
        CHECK(count == position_wins(&plain, (Stone)side, slow));
        CHECK(!memcmp(fast, slow, (size_t)count * sizeof(Move)));
        CHECK(position_evaluate(position, (Stone)side) == position_evaluate(&plain, (Stone)side));
    }
}

static void cache_make_unmake(void)
{
    int region;
    for (region = 0; region < 3; ++region) {
        RenjuRuleConfig config = {1, (WhiteOpening)region, 0};
        RuleSet rules = rules_renju(&config);
        Board board;
        SearchPosition position;
        SearchResult stats = {0};
        EvaluationWeights weights = evaluation_default_weights();
        PositionUndo history[60];
        int ply = 0;
        board_init(&board, 15);
        position_init(&position, &board, &rules, &weights, 1, 1, &stats);
        CHECK(position.cache_wins && !(rules.capabilities & RULES_LOCAL_LINES));
        check_wins(&position);
        while (ply < 60) {
            int offset, start = (int)(next_random() % 225u), found = 0;
            Stone side = ply % 2 ? STONE_WHITE : STONE_BLACK;
            Move move = move_none();
            for (offset = 0; offset < 225; ++offset) {
                int index = (start + offset) % 225;
                move.row = index / 15;
                move.col = index % 15;
                if (rules_is_legal(&rules, &position.board, move, side)) { found = 1; break; }
            }
            if (!found) break;
            position_make(&position, move, side, &history[ply++]);
            check_wins(&position);
            if (rules_after_move(&rules, &position.board, move) != GAME_ONGOING) break;
        }
        while (ply) {
            position_unmake(&position, &history[--ply]);
            check_wins(&position);
        }
        CHECK(!memcmp(&board, &position.board, sizeof(board)));
    }
}

static void same_search(void)
{
    Board board;
    RuleSet rules = rules_renju(NULL);
    SearchLimits limits = ai_default_limits();
    SearchResult slow, fast;
    int i;
    const Move stones[] = {{7,7},{8,8},{6,8},{8,6},{5,7},{9,6},{6,6},{9,8}};
    board_init(&board, 15);
    limits.max_depth = 3;
    limits.vcf_depth = 0;
    for (i = 0; i < 8; ++i) {
        board_place(&board, stones[i], i % 2 ? STONE_WHITE : STONE_BLACK);
        if (i % 2) {
            limits.use_fast_threats = 0;
            CHECK(ai_choose_move(&board, STONE_BLACK, &rules, &limits, NULL, &slow) == AI_OK);
            limits.use_fast_threats = 1;
            CHECK(ai_choose_move(&board, STONE_BLACK, &rules, &limits, NULL, &fast) == AI_OK);
            CHECK(fast.score == slow.score && move_equal(fast.move, slow.move));
            CHECK(fast.nodes == slow.nodes && fast.completed_depth == slow.completed_depth);
            CHECK(fast.fast_win_checks > 0 && fast.threat_checks == 0 && slow.threat_checks > 0);
        }
    }
}

int main(void)
{
    cache_make_unmake();
    same_search();
    puts("threat cache make/unmake and fixed-depth equivalence passed");
    return 0;
}
