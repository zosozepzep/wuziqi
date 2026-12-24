/* Inspect the fixed candidate pool before TT/history ordering. No search. */
#include "gomoku/ai.h"
#include "gomoku/renju_rules.h"
#include "gomoku/line_rules.h"
#include "position.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { Move move; int score; } Candidate;
static int compare(const void *left, const void *right)
{
    const Candidate *a = left, *b = right;
    if (a->score != b->score) return a->score > b->score ? -1 : 1;
    if (a->move.row != b->move.row) return a->move.row < b->move.row ? -1 : 1;
    return (a->move.col > b->move.col) - (a->move.col < b->move.col);
}

int main(int argc, char **argv)
{
    Board board;
    SearchPosition position;
    SearchResult stats = {0};
    EvaluationWeights weights = evaluation_default_weights();
    RuleSet course = rules_renju(NULL);
    const RuleSet *rules;
    Stone side;
    Candidate candidates[GOMOKU_MAX_CELLS];
    Move own[GOMOKU_MAX_CELLS], enemy[GOMOKU_MAX_CELLS];
    char color[16], rule[32], cells[32];
    int size, row, col, count = 0, own_count, enemy_count, i, windows = 1;
    FILE *file;
    if (argc == 3 && (!strcmp(argv[2], "0") || !strcmp(argv[2], "1"))) windows = argv[2][0] == '1';
    else if (argc != 2) return 2;
    if (!(file = fopen(argv[1], "r"))) return 2;
    if (fscanf(file,"%d %15s %31s",&size,color,rule) != 3 || !board_init(&board,size)) { fclose(file); return 2; }
    if (!strcmp(color,"black")) side = STONE_BLACK;
    else if (!strcmp(color,"white")) side = STONE_WHITE;
    else { fclose(file); return 2; }
    if (!strcmp(rule,"freestyle")) rules = rules_freestyle();
    else if (!strcmp(rule,"exact-five")) rules = rules_exact_five();
    else if (!strcmp(rule,"course2025") && size == 15) rules = &course;
    else { fclose(file); return 2; }
    for (row = 0; row < size; ++row) {
        if (fscanf(file,"%31s",cells) != 1 || strlen(cells) != (size_t)size) { fclose(file); return 2; }
        for (col = 0; col < size; ++col) {
            Move move = {row,col};
            if (cells[col] == 'X' || cells[col] == 'O') board_place(&board,move,cells[col] == 'X' ? STONE_BLACK : STONE_WHITE);
            else if (cells[col] != '.') { fclose(file); return 2; }
        }
    }
    if (fscanf(file,"%31s",cells) == 1) { fclose(file); return 2; }
    fclose(file);
    position_init(&position,&board,rules,&weights,1,1,&stats);
    position.window_ordering = windows;
    own_count = position_wins(&position,side,own);
    enemy_count = position_wins(&position,stone_other(side),enemy);
    if (own_count || enemy_count) {
        Move *forced = own_count ? own : enemy;
        int total = own_count ? own_count : enemy_count;
        for (i = 0; i < total; ++i)
            if (rules_is_legal(rules,&board,forced[i],side)) candidates[count++].move = forced[i];
    } else {
        Move fallback = move_none();
        for (row = 0; row < size; ++row) for (col = 0; col < size; ++col) {
            Move move = {row,col};
            if (!rules_is_legal(rules,&board,move,side)) continue;
            if (fallback.row < 0) fallback = move;
            if (position_nearby(&position,move)) candidates[count++].move = move;
        }
        if (!count && fallback.row >= 0) candidates[count++].move = fallback;
    }
    for (i = 0; i < count; ++i) candidates[i].score = position_move_order(&position,candidates[i].move,side);
    qsort(candidates,(size_t)count,sizeof(Candidate),compare);
    printf("{\"own_wins\":%d,\"enemy_wins\":%d,\"candidates\":[",own_count,enemy_count);
    for (i = 0; i < count; ++i)
        printf("%s{\"row\":%d,\"col\":%d,\"score\":%d,\"rank\":%d}",i ? "," : "",candidates[i].move.row,candidates[i].move.col,candidates[i].score,i+1);
    puts("]}");
    return 0;
}
