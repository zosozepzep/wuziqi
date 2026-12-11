#include "gomoku/adapters.h"
#include "gomoku/line_rules.h"
#include "gomoku/course_rules.h"
#include "gomoku/platform_clock.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static void usage(FILE *output)
{
    fprintf(output,
        "Usage: gomoku [options]\n"
        "  --mode human|selfplay|protocol|course|pvp|bench (default: human)\n"
        "  --human black|white            (default: black)\n"
        "  --size 5..19                   (default: 15)\n"
        "  --rules freestyle|exact-five|course2025\n"
        "                                (default: course2025 in course/pvp; else freestyle)\n"
        "  --center-first 0|1             (course2025 only; default: 1)\n"
        "  --white-opening any|upper|lower (course2025 only; default: any)\n"
        "  --draw-rule white|draw         (course2025 only; default: white, a full board counts for white)\n"
        "  --depth 1..32                  (default: 6; course default: 32, so the time budget decides)\n"
        "  --time-ms N                    (default: 1000; course default: 2500; 0 disables)\n"
        "  --nodes N                      (default: 0, unlimited)\n"
        "  --candidates 0..361            (default: 16; 0 = all nearby)\n"
        "  --tt-mb 0..1024                (default: 4; course default: 64; 0 disables cache)\n"
        "  --ordering 0|1                 (default: 1)\n"
        "  --incremental 0|1              (default: 1)\n"
        "  --fast-threats 0|1             (default: 1; exact queries and VCF filter)\n"
        "  --window-ordering 0|1          (default: 1; 0 = v0.5.2 contiguous-run move ordering)\n"
        "  --keep-fours 0|1               (default: 1; four-making moves ignore --candidates)\n"
        "  --verify-wins 0|1              (default: 1; check winning scores against an opponent VCF)\n"
        "  --modern-search 0|1            (default: 0; course default: 1 = PVS/LMR/aspiration/persistent TT)\n"
        "  --threads 1..16                (default: 1; course default: 4 = Lazy SMP + parallel deep DF-PN)\n"
        "  --eval classic|nn              (default: classic; course default: nn = embedded line-pattern network)\n"
        "  --vcf-depth 0..12              (default: 8; course2025: 0; 0 disables VCF)\n"
        "  --vcf-nodes N                  (default: 1000; 0 disables VCF)\n"
        "  --stats 0|1                    (default: 1; course default: 0 = no per-move search statistics on stderr)\n"
        "  --vct-depth 0..12              (default: 0; forcing search with fours and open threes at the root)\n"
        "  --vct-nodes N                  (default: 10000; node cap of each forcing search)\n"
        "  --book PATH                    (optional external .gbook binary opening book)\n"
        "  --version\n"
        "  --help\n"
        "course/pvp: 15x15, A1..O15; other adapters: row column, starting at 1.\n"
        "bench: fixed positions at --depth (default 8), course2025 unless --rules is given; budgets ignored.\n"
        "course time budget: 1..2800 ms, below the 3000 ms forfeit limit per move.\n"
        "exact-five does not implement Renju forbidden moves.\n");
}

static int number(const char *text, uint64_t maximum, uint64_t *value)
{
    char *end;
    unsigned long long parsed;
    const char *p;
    if (!*text) return 0;
    for (p = text; *p; ++p) if (*p < '0' || *p > '9') return 0;
    errno = 0;
    parsed = strtoull(text, &end, 10);
    if (errno || *end || parsed > maximum) return 0;
    *value = (uint64_t)parsed;
    return 1;
}

int main(int argc, char **argv)
{
    int i, size = 15, explicit_rules = 0, opening_option = 0, explicit_vcf = 0, explicit_time = 0, explicit_depth = 0;
    int explicit_eval = 0, explicit_tt = 0, explicit_modern = 0, explicit_threads = 0;
    int show_stats = 1, explicit_stats = 0;
    const char *mode = "human";
    Stone human_side = STONE_BLACK;
    const RuleSet *rules = rules_freestyle();
    CourseRuleConfig course_config = {1, WHITE_OPEN_ANY, 0};
    RuleSet course_rules = rules_course2025(&course_config);
    SearchLimits limits = ai_default_limits();
    Game game;
    limits.time_limit_ms = 1000;
    limits.now_ms = platform_now_ms;
    for (i = 1; i < argc; ++i) {
        const char *option = argv[i], *value;
        uint64_t parsed;
        if (strcmp(option, "--help") == 0) { usage(stdout); return 0; }
        if (strcmp(option, "--version") == 0) { puts("gomoku 0.7.1"); return 0; }
        if (++i == argc) { fprintf(stderr, "Missing value for %s.\n", option); return 2; }
        value = argv[i];
        if (strcmp(option, "--mode") == 0) {
            if (strcmp(value, "human") && strcmp(value, "selfplay") && strcmp(value, "protocol") &&
                strcmp(value, "course") && strcmp(value, "pvp") && strcmp(value, "bench")) goto bad;
            mode = value;
        } else if (strcmp(option, "--human") == 0) {
            if (strcmp(value, "black") == 0) human_side = STONE_BLACK;
            else if (strcmp(value, "white") == 0) human_side = STONE_WHITE;
            else goto bad;
        } else if (strcmp(option, "--rules") == 0) {
            explicit_rules = 1;
            if (strcmp(value, "freestyle") == 0) rules = rules_freestyle();
            else if (strcmp(value, "exact-five") == 0) rules = rules_exact_five();
            else if (strcmp(value, "course2025") == 0) rules = &course_rules;
            else goto bad;
        } else if (strcmp(option, "--center-first") == 0) {
            if (!number(value, 1, &parsed)) goto bad;
            course_config.center_first = (int)parsed;
            opening_option = 1;
        } else if (strcmp(option, "--white-opening") == 0) {
            if (strcmp(value, "any") == 0) course_config.white_opening = WHITE_OPEN_ANY;
            else if (strcmp(value, "upper") == 0) course_config.white_opening = WHITE_OPEN_UPPER;
            else if (strcmp(value, "lower") == 0) course_config.white_opening = WHITE_OPEN_LOWER;
            else goto bad;
            opening_option = 1;
        } else if (strcmp(option, "--draw-rule") == 0) {
            if (strcmp(value, "white") == 0) course_config.plain_draw = 0;
            else if (strcmp(value, "draw") == 0) course_config.plain_draw = 1;
            else goto bad;
            opening_option = 1;
        } else if (strcmp(option, "--size") == 0) {
            if (!number(value, GOMOKU_MAX_SIZE, &parsed) || parsed < GOMOKU_MIN_SIZE) goto bad;
            size = (int)parsed;
        } else if (strcmp(option, "--depth") == 0) {
            if (!number(value, AI_MAX_DEPTH, &parsed) || parsed == 0) goto bad;
            limits.max_depth = (int)parsed;
            explicit_depth = 1;
        } else if (strcmp(option, "--candidates") == 0) {
            if (!number(value, GOMOKU_MAX_CELLS, &parsed)) goto bad;
            limits.max_candidates = (int)parsed;
        } else if (strcmp(option, "--tt-mb") == 0) {
            if (!number(value, 1024, &parsed)) goto bad;
            limits.tt_mb = (int)parsed;
            explicit_tt = 1;
        } else if (strcmp(option, "--threads") == 0) {
            if (!number(value, 16, &parsed) || parsed == 0) goto bad;
            limits.threads = (int)parsed;
            explicit_threads = 1;
        } else if (strcmp(option, "--ordering") == 0 || strcmp(option, "--incremental") == 0 || strcmp(option, "--fast-threats") == 0 ||
                   strcmp(option, "--window-ordering") == 0 || strcmp(option, "--keep-fours") == 0 ||
                   strcmp(option, "--verify-wins") == 0 || strcmp(option, "--modern-search") == 0) {
            if (!number(value, 1, &parsed)) goto bad;
            if (strcmp(option, "--ordering") == 0) limits.use_ordering = (int)parsed;
            else if (strcmp(option, "--window-ordering") == 0) limits.use_window_ordering = (int)parsed;
            else if (strcmp(option, "--keep-fours") == 0) limits.keep_fours = (int)parsed;
            else if (strcmp(option, "--verify-wins") == 0) limits.verify_wins = (int)parsed;
            else if (strcmp(option, "--incremental") == 0) limits.use_incremental = (int)parsed;
            else if (strcmp(option, "--modern-search") == 0) { limits.use_modern_search = (int)parsed; explicit_modern = 1; }
            else limits.use_fast_threats = (int)parsed;
        } else if (strcmp(option, "--eval") == 0) {
            if (strcmp(value, "classic") && strcmp(value, "nn")) goto bad;
            limits.use_nn = strcmp(value, "nn") == 0;
            explicit_eval = 1;
        } else if (strcmp(option, "--stats") == 0) {
            if (!number(value, 1, &parsed)) goto bad;
            show_stats = (int)parsed;
            explicit_stats = 1;
        } else if (strcmp(option, "--book") == 0) {
            if (!ai_load_opening_book(value)) {
                fprintf(stderr, "Failed to load opening book: %s\n", value);
                return 2;
            }
        } else if (strcmp(option, "--vct-depth") == 0) {
            if (!number(value, AI_MAX_VCF_DEPTH, &parsed)) goto bad;
            limits.vct_depth = (int)parsed;
        } else if (strcmp(option, "--vct-nodes") == 0) {
            if (!number(value, UINT64_MAX, &parsed) || !parsed) goto bad;
            limits.vct_nodes = parsed;
        } else if (strcmp(option, "--vcf-depth") == 0) {
            if (!number(value, AI_MAX_VCF_DEPTH, &parsed)) goto bad;
            limits.vcf_depth = (int)parsed;
            explicit_vcf = 1;
        } else if (strcmp(option, "--time-ms") == 0 || strcmp(option, "--nodes") == 0 || strcmp(option, "--vcf-nodes") == 0) {
            if (!number(value, UINT64_MAX, &parsed)) goto bad;
            if (strcmp(option, "--time-ms") == 0) { limits.time_limit_ms = parsed; explicit_time = 1; }
            else if (strcmp(option, "--nodes") == 0) limits.node_limit = parsed;
            else limits.vcf_nodes = parsed;
        } else goto bad;
        continue;
bad:
        fprintf(stderr, "Invalid option/value: %s %s\n", option, value);
        usage(stderr);
        return 2;
    }
    if (!explicit_rules && (!strcmp(mode, "course") || !strcmp(mode, "pvp") || !strcmp(mode, "bench"))) rules = &course_rules;
    /* Course VCF is available, but the short-budget development comparison
     * has not established a strength gain. Keep it opt-in for this ruleset. */
    if (rules == &course_rules && !explicit_vcf) limits.vcf_depth = 0;
    if ((rules == &course_rules || !strcmp(mode, "course") || !strcmp(mode, "pvp")) && size != 15) {
        fputs("The historical course profile requires --size 15.\n", stderr);
        return 2;
    }
    if (opening_option && rules != &course_rules) {
        fputs("Opening options require --rules course2025.\n", stderr);
        return 2;
    }
    if (!strcmp(mode, "course") && !explicit_time) limits.time_limit_ms = 2500;
    /* Course play is always timed: let the clock, not a shallow depth cap, end the search. */
    if (!strcmp(mode, "course") && !explicit_depth) limits.max_depth = AI_MAX_DEPTH;
    if (!strcmp(mode, "course") && !explicit_tt) limits.tt_mb = 64;
    if (!strcmp(mode, "course") && !explicit_modern) limits.use_modern_search = 1;
    if (!strcmp(mode, "course") && !explicit_threads) limits.threads = 4;
    /* The network passed the final gate against the classic evaluation (docs/VALIDATION_V07.md). */
    if (!strcmp(mode, "course") && !explicit_eval) limits.use_nn = 1;
    /* At the board the operator reads the move off the screen; search statistics only get in the way. */
    if (!strcmp(mode, "course") && !explicit_stats) show_stats = 0;
    if (!strcmp(mode, "course") && (!limits.time_limit_ms || limits.time_limit_ms > 2800)) {
        fputs("Course mode requires --time-ms 1..2800 (margin below the 3000 ms forfeit limit).\n", stderr);
        return 2;
    }
    if (!strcmp(mode, "bench")) {
        if (size != 15) { fputs("Bench mode requires --size 15.\n", stderr); return 2; }
        limits.time_limit_ms = 0;
        limits.node_limit = 0;
        if (!explicit_depth) limits.max_depth = 8;
        return bench_run(rules, &limits, stdout);
    }
    if (!game_init(&game, size, rules)) return 2;
    if (!strcmp(mode, "course") || !strcmp(mode, "pvp")) {
        if (rules == &course_rules) fprintf(stdout, "Opening: center-first=%d, white-first=%s.\n",
            course_config.center_first, course_config.white_opening == WHITE_OPEN_UPPER ? "rows 9..15" :
            course_config.white_opening == WHITE_OPEN_LOWER ? "rows 1..7" : "unrestricted (configurable)");
        return course_terminal_run(&game, &limits, human_side, !strcmp(mode, "pvp"), stdin, stdout,
                                   show_stats ? stderr : NULL);
    }
    if (strcmp(mode, "protocol") == 0)
        return text_protocol_run(&game, &limits, stdin, stdout, show_stats ? stderr : NULL);
    if (strcmp(mode, "selfplay") == 0) human_side = STONE_EMPTY;
    return terminal_run(&game, &limits, human_side, stdin, stdout, show_stats ? stderr : NULL);
}
