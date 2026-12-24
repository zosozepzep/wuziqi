/* 连续冲四算杀（VCF）模块：包含根节点完整证明版与供主搜索叶节点调用的轻量快速版。 */
#include "search_internal.h"
#include <stdlib.h>
#include <string.h>

typedef struct { Move move; int score; } Attack;
typedef struct {
    SearchPosition *position;
    SearchBudget *budget;
    uint64_t nodes, node_cap, started, time_cap;
} VcfSearch;

/* 返回 VCF 求解结果的字符串名称 */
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

/* 检查全局搜索预算或 VCF 局部时间预算是否已耗尽 */
static int limited(VcfSearch *search)
{
    const SearchLimits *limits = search->budget->limits;
    if (budget_check(search->budget)) return 1;
    return search->time_cap && limits->now_ms(limits->clock_context) - search->started >= search->time_cap;
}

/* 按静态排序分降序排列冲四进攻候选，分值相同时按坐标保证确定性 */
static int attack_order(const void *left, const void *right)
{
    const Attack *a = (const Attack *)left, *b = (const Attack *)right;
    if (a->score != b->score) return a->score > b->score ? -1 : 1;
    if (a->move.row != b->move.row) return a->move.row < b->move.row ? -1 : 1;
    return (a->move.col > b->move.col) - (a->move.col < b->move.col);
}

/* 选择防守方的代表性合法应手，保证主变线路中每一步均符合规则（不把黑子落入禁点） */
static Move representative_defense(SearchPosition *position, Stone side, const Move *wins, int count)
{
    int i, row, col;
    for (i = 0; i < count; ++i)
        if (rules_is_legal(position->rules, &position->board, wins[i], side)) return wins[i];
    /* 若唯一的挡四点对黑方构成禁手，则任选一手其他合法应手以展示白方必成五的合法主线 */
    for (row = 0; row < position->board.size; ++row)
        for (col = 0; col < position->board.size; ++col) {
            Move move = {row, col};
            if (rules_is_legal(position->rules, &position->board, move, side)) return move;
        }
    return move_none();
}

/* 递归连续冲四求解：优先检查一步胜与对手反击，仅在制造新胜点且对手无即时反杀时继续延伸 */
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
            attacks[count++].score = position_move_order_fast(position, move, side);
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
        position_make_vct(position, attack, side, &attack_undo);
        counters = position_wins(position, stone_other(side), enemy);
        threats = position_wins(position, side, wins);
        if (!counters && threats) {
            /* 单个胜点迫使对手唯一合法堵四；多个胜点或堵点为禁手则无论对手如何合法防守均必败。
             * 该强制防守推导依赖规则声明的 RULES_STABLE_WIN_POINTS 契约。 */
            Move defense = representative_defense(position, stone_other(side), wins, threats);
            if (defense.row < 0) {
                /* 防守方无任何合法着法时无法用常规主线表示，返回 unknown 交由主搜索裁定 */
                status = VCF_UNKNOWN;
            } else {
                position_make_vct(position, defense, stone_other(side), &defense_undo);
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
                position_unmake_vct(position, &defense_undo);
            }
        }
        position_unmake_vct(position, &attack_undo);
        if (status == VCF_WIN) return VCF_WIN;
        if (status == VCF_UNKNOWN) unknown = 1;
    }
    return unknown ? VCF_UNKNOWN : VCF_NOT_FOUND;
}

/* 完整连续冲四求解入口 */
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

/* 轻量快速 VCF 上下文：附带 64 槽位失败局面小哈希表以避免重复试探 */
typedef struct {
    SearchPosition *position;
    SearchBudget *budget;
    int nodes, node_cap;
    uint64_t failed_keys[64];
} QuickVcf;

/* 供 Alpha-Beta 叶节点调用的轻量连续冲四递归求解（跳过神经网络特征累加更新） */
static int quick_vcf_solve(QuickVcf *qv, Stone side, int depth, int is_root,
                           Move *out_move, int *out_length)
{
    SearchPosition *pos = qv->position;
    Move wins[GOMOKU_MAX_CELLS], enemy[GOMOKU_MAX_CELLS];
    Move attacks[GOMOKU_MAX_CELLS];
    int own_count, enemy_count, count = 0, row, col, i;
    int size = pos->board.size;
    uint64_t key;
    if (depth <= 0 || qv->nodes >= qv->node_cap || budget_check(qv->budget)) return 0;
    ++qv->nodes;
    own_count = position_wins(pos, side, wins);
    if (own_count) {
        for (i = 0; i < own_count; ++i) {
            if (rules_is_legal(pos->rules, &pos->board, wins[i], side)) {
                if (out_move) *out_move = wins[i];
                if (out_length) *out_length = 1;
                return 1;
            }
        }
    }
    enemy_count = position_wins(pos, stone_other(side), enemy);
    if (enemy_count > 1) return 0;
    key = position_key(pos, side);
    if (!is_root && qv->failed_keys[(key >> 6) & 63u] == key) return 0;

    if (enemy_count == 1) {
        Move m = enemy[0];
        if (pos->board.cells[m.row][m.col] == STONE_EMPTY &&
            (!pos->fast_threats || !pos->rules->may_create_threat ||
             pos->rules->may_create_threat(&pos->board, m, side, pos->rules->context)) &&
            rules_is_legal(pos->rules, &pos->board, m, side)) {
            attacks[count++] = m;
        }
    } else if (pos->use_nn && pos->incremental) {
        /* 借助 O(1) 线型威胁标志 nn_cell_flags 与 5x5 邻域快速筛出全部冲四候选，并优先活四/双四 */
        unsigned four_bit = (side == STONE_BLACK) ? NN_FLAG_BLACK_FOUR : NN_FLAG_WHITE_FOUR;
        int priority_end = 0;
        for (row = 0; row < size; ++row) {
            const unsigned short *nb_row = pos->neighbors + row * GOMOKU_MAX_SIZE;
            for (col = 0; col < size; ++col) {
                Move m;
                if (!nb_row[col] || pos->board.cells[row][col] != STONE_EMPTY) continue;
                m.row = row; m.col = col;
                if (!(nn_cell_flags(&pos->nn, m) & four_bit)) continue;
                if (!rules_is_legal(pos->rules, &pos->board, m, side)) continue;
                if (nn_cell_has_two_four_points(&pos->nn, m, side)) {
                    attacks[count] = attacks[priority_end];
                    attacks[priority_end++] = m;
                    ++count;
                } else {
                    attacks[count++] = m;
                }
            }
        }
        if (!count) return 0;
        if (is_root) memset(qv->failed_keys, 0, sizeof(qv->failed_keys));
    } else {
        for (row = 0; row < size; ++row) {
            for (col = 0; col < size; ++col) {
                Move m = {row, col};
                if (pos->board.cells[row][col] != STONE_EMPTY) continue;
                if (pos->fast_threats && pos->rules->may_create_threat &&
                    !pos->rules->may_create_threat(&pos->board, m, side, pos->rules->context))
                    continue;
                if (!rules_is_legal(pos->rules, &pos->board, m, side)) continue;
                attacks[count++] = m;
            }
        }
    }

    for (i = 0; i < count; ++i) {
        PositionUndo attack_undo, defense_undo;
        Move attack = attacks[i];
        int threats, counters, won = 0, child_len = 0;
        if (qv->nodes >= qv->node_cap || budget_check(qv->budget)) return 0;
        position_make_vct(pos, attack, side, &attack_undo);
        counters = position_wins(pos, stone_other(side), enemy);
        threats = position_wins(pos, side, wins);
        if (!counters && threats) {
            Move defense = representative_defense(pos, stone_other(side), wins, threats);
            if (defense.row >= 0) {
                if (threats > 1) {
                    won = 1;
                    child_len = 1;
                } else if (!rules_is_legal(pos->rules, &pos->board, wins[0], stone_other(side))) {
                    won = 1;
                    child_len = 1;
                } else {
                    position_make_vct(pos, defense, stone_other(side), &defense_undo);
                    if (rules_after_move(pos->rules, &pos->board, defense) == GAME_ONGOING) {
                        won = quick_vcf_solve(qv, side, depth - 1, 0, NULL, &child_len);
                    }
                    position_unmake_vct(pos, &defense_undo);
                }
            }
        }
        position_unmake_vct(pos, &attack_undo);
        if (won) {
            if (out_move) *out_move = attack;
            if (out_length) *out_length = child_len + 2;
            return 1;
        }
    }
    if (!is_root) qv->failed_keys[(key >> 6) & 63u] = key;
    return 0;
}

/* 主搜索内部快速 VCF 入口：将消耗节点计入总 VCF 统计 */
int vcf_quick_win(SearchPosition *position, Stone side, SearchBudget *budget,
                  int max_depth, int node_cap, Move *out_move, int *out_length)
{
    QuickVcf qv;
    if (max_depth <= 0 || node_cap <= 0 || !position->cache_wins) return 0;
    if (!(position->rules->capabilities & (RULES_LOCAL_LINES | RULES_STABLE_WIN_POINTS))) return 0;
    qv.position = position;
    qv.budget = budget;
    qv.nodes = 0;
    qv.node_cap = node_cap;
    if (!position->use_nn) memset(qv.failed_keys, 0, sizeof(qv.failed_keys));
    if (quick_vcf_solve(&qv, side, max_depth, 1, out_move, out_length)) {
        budget->stats->vcf_nodes += (uint64_t)qv.nodes;
        return 1;
    }
    budget->stats->vcf_nodes += (uint64_t)qv.nodes;
    return 0;
}
