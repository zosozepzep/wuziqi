/* Small analysis/benchmark executable. Position format: size side rules, then N rows. */
#include "gomoku/ai.h"
#include "gomoku/line_rules.h"
#include "gomoku/renju_rules.h"
#include "gomoku/platform_clock.h"
#include "search_internal.h"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    Board board;
    SearchLimits limits = ai_default_limits();
    SearchResult result;
    const RuleSet *rules;
    RenjuRuleConfig course_config = {1, WHITE_OPEN_ANY, 0};
    RuleSet course_rules = rules_renju(&course_config);
    Stone side;
    FILE *file;
    char color[16], rule[32], cells[32];
    int size, row, col, i, vcf_only = 0;
    if (argc > 1 && !strcmp(argv[argc - 1], "--vcf-only")) { vcf_only = 1; --argc; }
    if (argc < 2 || argc > 17) {
        fprintf(stderr, "Usage: gomoku_probe FILE [depth tt_mb ordering incremental vcf_depth vcf_nodes nodes time_ms center_first white_opening fast_threats window_ordering keep_fours verify_wins use_nn] [--vcf-only]\n");
        return 2;
    }
    for (i = 2; i < argc; ++i) {
        char *end;
        unsigned long long value;
        errno = 0;
        value = strtoull(argv[i], &end, 10);
        if (errno || *end || end == argv[i] || argv[i][0] == '-' || (i <= 6 && value > 256)) return 2;
        if (i == 2) limits.max_depth = (int)value;
        if (i == 3) limits.tt_mb = (int)value;
        if (i == 4) limits.use_ordering = (int)value;
        if (i == 5) limits.use_incremental = (int)value;
        if (i == 6) limits.vcf_depth = (int)value;
        if (i == 7) limits.vcf_nodes = (uint64_t)value;
        if (i == 8) limits.node_limit = (uint64_t)value;
        if (i == 9) limits.time_limit_ms = (uint64_t)value;
        if (i == 10) { if (value > 1) return 2; course_config.center_first = (int)value; }
        if (i == 11) { if (value > 2) return 2; course_config.white_opening = (WhiteOpening)value; }
        if (i == 12) { if (value > 1) return 2; limits.use_fast_threats = (int)value; }
        if (i == 13) { if (value > 1) return 2; limits.use_window_ordering = (int)value; }
        if (i == 14) { if (value > 1) return 2; limits.keep_fours = (int)value; }
        if (i == 15) { if (value > 1) return 2; limits.verify_wins = (int)value; }
        if (i == 16) { if (value > 1) return 2; limits.use_nn = (int)value; }
    }
    file = fopen(argv[1], "r");
    if (!file) return 2;
    if (fscanf(file, "%d %15s %31s", &size, color, rule) != 3 || !board_init(&board, size)) { fclose(file); return 2; }
    if (strcmp(color, "black") == 0) side = STONE_BLACK;
    else if (strcmp(color, "white") == 0) side = STONE_WHITE;
    else { fclose(file); return 2; }
    if (strcmp(rule, "freestyle") == 0) rules = rules_freestyle();
    else if (strcmp(rule, "exact-five") == 0) rules = rules_exact_five();
    else if (strcmp(rule, "course2025") == 0 && size == 15) rules = &course_rules;
    else { fclose(file); return 2; }
    for (row = 0; row < size; ++row) {
        if (fscanf(file, "%31s", cells) != 1 || strlen(cells) != (size_t)size) { fclose(file); return 2; }
        for (col = 0; col < size; ++col) {
            Move move = {row,col};
            if (cells[col] == 'X' || cells[col] == 'O') board_place(&board, move, cells[col] == 'X' ? STONE_BLACK : STONE_WHITE);
            else if (cells[col] != '.') { fclose(file); return 2; }
        }
    }
    if (fscanf(file, "%31s", cells) == 1) { fclose(file); return 2; }
    fclose(file);
    limits.now_ms = platform_now_ms;
    if (vcf_only) {
        SearchPosition position;
        EvaluationWeights weights = evaluation_default_weights();
        SearchBudget budget = {0};
        VcfResult proof;
        if (limits.vcf_depth < 0 || limits.vcf_depth > AI_MAX_VCF_DEPTH ||
            (limits.use_incremental != 0 && limits.use_incremental != 1)) return 2;
        if (rules_position_result(rules, &board) != GAME_ONGOING) return 1;
        memset(&result, 0, sizeof(result));
        result.move = move_none();
        budget.limits = &limits;
        budget.stats = &result;
        budget.started = platform_now_ms(NULL);
        position_init(&position, &board, rules, &weights, limits.use_incremental, limits.use_fast_threats, &result);
        position.window_ordering = limits.use_window_ordering;
        if (limits.use_nn) position_enable_nn(&position);
        vcf_search(&position, side, &budget, limits.vcf_depth, limits.vcf_nodes, 0, &proof);
        result.vcf_status = proof.status;
        result.vcf_nodes = proof.nodes;
        result.pv_length = proof.length;
        memcpy(result.pv, proof.line, (size_t)proof.length * sizeof(Move));
        result.stop = budget.stop;
        if (proof.status == VCF_WIN) {
            result.move = proof.line[0];
            result.score = AI_MATE_SCORE - proof.length;
            result.stop = AI_STOP_VCF;
        }
        result.elapsed_ms = platform_now_ms(NULL) - budget.started;
    } else if (ai_choose_move(&board, side, rules, &limits, NULL, &result) != AI_OK) return 1;
    printf("{\"row\":%d,\"col\":%d,\"score\":%d,\"depth\":%d,\"nodes\":%" PRIu64
           ",\"elapsed_ms\":%" PRIu64 ",\"tt_hits\":%" PRIu64 ",\"tt_cutoffs\":%" PRIu64
           ",\"threat_checks\":%" PRIu64 ",\"eval_calls\":%" PRIu64 ",\"line_updates\":%" PRIu64
           ",\"tt_bytes\":%zu,\"vcf_nodes\":%" PRIu64 ",\"vcf\":\"%s\",\"stop\":\"%s\""
           ",\"fast_win_checks\":%" PRIu64 ",\"vcf_candidates\":%" PRIu64
           ",\"vcf_filtered\":%" PRIu64 ",\"vcf_attack_checks\":%" PRIu64 ",\"kept_fours\":%" PRIu64 ",\"verify_rejections\":%d,\"pv\":[",
           result.move.row, result.move.col, result.score, result.completed_depth, result.nodes,
           result.elapsed_ms, result.tt_hits, result.tt_cutoffs, result.threat_checks, result.eval_calls,
           result.line_updates, result.tt_bytes, result.vcf_nodes, vcf_status_name(result.vcf_status), search_stop_name(result.stop),
           result.fast_win_checks, result.vcf_candidates, result.vcf_filtered, result.vcf_attack_checks, result.kept_fours, result.verify_rejections);
    for (i = 0; i < result.pv_length; ++i) printf("%s[%d,%d]", i ? "," : "", result.pv[i].row, result.pv[i].col);
    puts("]}");
    return 0;
}
