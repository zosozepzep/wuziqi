#include "gomoku/adapters.h"
#include <inttypes.h>

/* Fixed positions searched to a fixed depth: the node counts are the same on
 * every machine, so the ratio of nodes per second is a speed ratio. */
typedef struct { int count; Move moves[24]; } BenchPosition;

static const BenchPosition positions[] = {
    {6, {{7,7},{6,6},{6,8},{8,6},{8,8},{5,7}}},
    {15, {{7,7},{9,5},{7,6},{9,9},{7,5},{7,4},{6,6},{9,6},{4,6},{8,6},{5,7},{9,7},{9,8},{9,4},{9,3}}},
    {24, {{7,7},{10,6},{10,9},{7,5},{6,9},{8,6},{5,6},{4,10},{7,6},{6,7},{8,7},{9,8},
          {7,8},{9,6},{7,9},{7,10},{8,9},{9,9},{9,7},{4,9},{6,10},{11,7},{5,11},{8,8}}}
};

int bench_run(const RuleSet *rules, const SearchLimits *limits, FILE *output)
{
    uint64_t total_nodes = 0, total_ms = 0;
    int index, i;
    for (index = 0; index < (int)(sizeof(positions) / sizeof(positions[0])); ++index) {
        Game game;
        SearchResult result;
        uint64_t started, elapsed;
        if (!game_init(&game, 15, rules)) return 2;
        for (i = 0; i < positions[index].count; ++i)
            if (game_play(&game, positions[index].moves[i]) != PLAY_OK || game.result != GAME_ONGOING) return 2;
        started = limits->now_ms(limits->clock_context);
        if (ai_choose_move(&game.board, game.to_move, rules, limits, NULL, &result) != AI_OK) return 1;
        elapsed = limits->now_ms(limits->clock_context) - started;
        fprintf(output, "BENCH position=%d depth=%d nodes=%" PRIu64 " ms=%" PRIu64 "\n",
                index + 1, limits->max_depth, result.nodes, elapsed);
        total_nodes += result.nodes;
        total_ms += elapsed;
    }
    fprintf(output, "BENCH total nodes=%" PRIu64 " ms=%" PRIu64 " nps=%" PRIu64 "\n",
            total_nodes, total_ms, total_ms ? total_nodes * 1000 / total_ms : 0);
    return 0;
}
