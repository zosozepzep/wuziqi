/* Runs the forcing search on positions read from standard input.
 * usage: gomoku_vct_probe DEPTH NODE_CAP
 * Input, one position per line: count row col row col ... (black first,
 * course rules; the side to move attacks).
 * Output per line: status nodes length ms */
#include "gomoku/ai.h"
#include "gomoku/renju_rules.h"
#include "gomoku/platform_clock.h"
#include "search_internal.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    RenjuRuleConfig config = {1, WHITE_OPEN_ANY, 0};
    RuleSet rules = rules_renju(&config);
    EvaluationWeights weights = evaluation_default_weights();
    int depth, count;
    uint64_t cap;
    if (argc != 3 && argc != 4) return 2; /* optional third argument: 1 = order moves with the network */
    depth = atoi(argv[1]);
    cap = strtoull(argv[2], NULL, 10);
    while (scanf("%d", &count) == 1) {
        SearchLimits limits = ai_default_limits();
        SearchPosition position;
        SearchResult stats;
        SearchBudget budget;
        VcfResult proof;
        Board board;
        uint64_t started;
        int index;
        if (!board_init(&board, 15)) return 2;
        for (index = 0; index < count; ++index) {
            Move move;
            if (scanf("%d %d", &move.row, &move.col) != 2 ||
                !board_place(&board, move, index % 2 ? STONE_WHITE : STONE_BLACK)) return 2;
        }
        memset(&stats, 0, sizeof(stats));
        memset(&budget, 0, sizeof(budget));
        budget.limits = &limits;
        budget.stats = &stats;
        position_init(&position, &board, &rules, &weights, 1, 1, &stats);
        position.window_ordering = 1;
        if (argc == 4 && atoi(argv[3])) position_enable_nn(&position);
        started = platform_now_ms(NULL);
        vct_search(&position, count % 2 ? STONE_WHITE : STONE_BLACK, &budget, depth, cap, 0, &proof);
        printf("%s %" PRIu64 " %d %" PRIu64 "\n", vcf_status_name(proof.status), proof.nodes, proof.length,
               platform_now_ms(NULL) - started);
    }
    return 0;
}
