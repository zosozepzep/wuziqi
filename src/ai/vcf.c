#include "search_internal.h"
#include <stdlib.h>
#include <string.h>

typedef struct { Move move; int score; } Attack;
typedef struct {
    SearchPosition *position;
    SearchBudget *budget;
    uint64_t nodes, node_cap, started, time_cap;
} VcfSearch;

const char *vcf_status_name(VcfStatus status)
{
    switch (status) {
        case VCF_WIN: return "win";
        case VCF_UNKNOWN: return "unknown";
        case VCF_UNSUPPORTED: return "unsupported";
        case VCF_DISABLED: return "disabled";
        default: return "not_found";
    }
}

static int limited(VcfSearch *search)
{
    const SearchLimits *limits = search->budget->limits;
    if (budget_check(search->budget)) return 1;
    return search->time_cap && limits->now_ms(limits->clock_context) - search->started >= search->time_cap;
}

static int attack_order(const void *left, const void *right)
{
    const Attack *a = (const Attack *)left, *b = (const Attack *)right;
    if (a->score != b->score) return a->score > b->score ? -1 : 1;
    if (a->move.row != b->move.row) return a->move.row < b->move.row ? -1 : 1;
    return (a->move.col > b->move.col) - (a->move.col < b->move.col);
}

static Move representative_defense(SearchPosition *position, Stone side, const Move *wins, int count)
{
    int i, row, col;
    for (i = 0; i < count; ++i)
        if (rules_is_legal(position->rules, &position->board, wins[i], side)) return wins[i];
    /* If the forced block is forbidden, every legal defense leaves a win.
     * Keep the PV legal by showing an actual alternative, never by placing
     * the black stone on the forbidden point. */
    for (row = 0; row < position->board.size; ++row)
        for (col = 0; col < position->board.size; ++col) {
            Move move = {row, col};
            if (rules_is_legal(position->rules, &position->board, move, side)) return move;
        }
    return move_none();
}

static VcfStatus solve(VcfSearch *search, Stone side, int depth, VcfResult *proof)
{
    SearchPosition *position = search->position;
    Move wins[GOMOKU_MAX_CELLS], enemy[GOMOKU_MAX_CELLS];
    Attack attacks[GOMOKU_MAX_CELLS];
    int own_count, enemy_count, count = 0, row, col, i, unknown = 0;
    if (depth <= 0 || limited(search) || search->nodes >= search->node_cap) return VCF_UNKNOWN;
    if (!budget_enter(search->budget)) return VCF_UNKNOWN;
    ++search->nodes;
    own_count = position_wins(position, side, wins);
    if (own_count) {
        proof->line[0] = wins[0];
        proof->length = 1;
        return VCF_WIN;
    }
    enemy_count = position_wins(position, stone_other(side), enemy);
    if (enemy_count > 1) return VCF_NOT_FOUND;
    for (row = 0; row < position->board.size; ++row)
        for (col = 0; col < position->board.size; ++col) {
            Move move = {row, col};
            if (enemy_count && !move_equal(move, enemy[0])) continue;
            if (board_at(&position->board, move) != STONE_EMPTY) continue;
            ++search->budget->stats->vcf_candidates;
            if (position->fast_threats && position->rules->may_create_threat &&
                !position->rules->may_create_threat(&position->board, move, side, position->rules->context)) {
                ++search->budget->stats->vcf_filtered;
                continue;
            }
            if (!rules_is_legal(position->rules, &position->board, move, side)) continue;
            attacks[count].move = move;
            attacks[count++].score = evaluate_move_order(&position->board, move, side, &position->weights);
        }
    qsort(attacks, (size_t)count, sizeof(Attack), attack_order);
    for (i = 0; i < count; ++i) {
        PositionUndo attack_undo, defense_undo;
        VcfResult child;
        VcfStatus status = VCF_NOT_FOUND;
        Move attack = attacks[i].move;
        int threats, counters;
        if (limited(search) || search->nodes >= search->node_cap) return VCF_UNKNOWN;
        ++search->budget->stats->vcf_attack_checks;
        position_make(position, attack, side, &attack_undo);
        counters = position_wins(position, stone_other(side), enemy);
        threats = position_wins(position, side, wins);
        if (!counters && threats) {
            /* One winning point forces a legal block. Multiple points, or a
             * forbidden block, leave a win after every legal defense. This
             * deduction requires the stable-winning-point rule contract. */
            Move defense = representative_defense(position, stone_other(side), wins, threats);
            if (defense.row < 0) {
                /* No legal defender move cannot be represented by this PV
                 * format. Let ordinary search adjudicate the forced foul. */
                status = VCF_UNKNOWN;
            } else {
                position_make(position, defense, stone_other(side), &defense_undo);
                if (rules_after_move(position->rules, &position->board, defense) == GAME_ONGOING) {
                    memset(&child, 0, sizeof(child));
                    status = solve(search, side, depth - 1, &child);
                    if (status == VCF_WIN) {
                        proof->line[0] = attack;
                        proof->line[1] = defense;
                        memcpy(proof->line + 2, child.line, (size_t)child.length * sizeof(Move));
                        proof->length = child.length + 2;
                    }
                }
                position_unmake(position, &defense_undo);
            }
        }
        position_unmake(position, &attack_undo);
        if (status == VCF_WIN) return VCF_WIN;
        if (status == VCF_UNKNOWN) unknown = 1;
    }
    return unknown ? VCF_UNKNOWN : VCF_NOT_FOUND;
}

void vcf_search(SearchPosition *position, Stone side, SearchBudget *budget,
                int depth, uint64_t node_cap, uint64_t time_cap_ms, VcfResult *result)
{
    VcfSearch search;
    memset(result, 0, sizeof(*result));
    if (!depth || !node_cap) { result->status = VCF_DISABLED; return; }
    if (!(position->rules->capabilities & (RULES_LOCAL_LINES | RULES_STABLE_WIN_POINTS))) {
        result->status = VCF_UNSUPPORTED;
        return;
    }
    memset(&search, 0, sizeof(search));
    search.position = position;
    search.budget = budget;
    search.node_cap = node_cap;
    search.time_cap = time_cap_ms;
    if (budget->limits->now_ms) search.started = budget->limits->now_ms(budget->limits->clock_context);
    result->status = solve(&search, side, depth, result);
    result->nodes = search.nodes;
    if (result->status != VCF_WIN) result->length = 0;
}
