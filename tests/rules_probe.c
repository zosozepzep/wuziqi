/* Batch rule-query bridge for differential tests; no search or adjudication
 * logic of its own. Input: side center white_open row col 225 cells (.XO). */
#include "gomoku/renju_rules.h"
#include <stdio.h>
#include <string.h>

int main(void)
{
    static const char *fouls[] = {"none", "overline", "double_four", "double_three"};
    char cells[226];
    int side, center, opening, row, col, count;
    while ((count = scanf("%d %d %d %d %d %225s", &side, &center, &opening, &row, &col, cells)) != EOF) {
        RenjuRuleConfig config;
        RuleSet rules;
        Board board, before;
        Move move;
        int i, playable, legal, winning, candidate;
        RenjuFoul foul;
        GameResult result;
        if (count != 6 || strlen(cells) != 225 || side < 1 || side > 2 || center < 0 || center > 1 || opening < 0 || opening > 2) return 2;
        move.row = row;
        move.col = col;
        config.center_first = center;
        config.white_opening = (WhiteOpening)opening;
        config.plain_draw = 1; /* The Python oracle keeps reporting a plain draw. */
        rules = rules_renju(&config);
        board_init(&board, 15);
        for (i = 0; i < 225; ++i) {
            Move at = {i / 15, i % 15};
            if (cells[i] == 'X' || cells[i] == 'O') board_place(&board, at, cells[i] == 'X' ? STONE_BLACK : STONE_WHITE);
            else if (cells[i] != '.') return 2;
        }
        before = board;
        playable = rules_is_playable(&rules, &board, move, (Stone)side);
        legal = rules_is_legal(&rules, &board, move, (Stone)side);
        winning = rules.is_winning_move(&board, move, (Stone)side, rules.context);
        candidate = rules.may_create_threat(&board, move, (Stone)side, rules.context);
        if (memcmp(&board, &before, sizeof(board))) return 3;
        if (!board_place(&board, move, (Stone)side)) return 2;
        before = board;
        foul = renju_foul_after_move(&board, move);
        result = rules_after_move(&rules, &board, move);
        if (memcmp(&board, &before, sizeof(board))) return 3;
        printf("{\"playable\":%d,\"legal\":%d,\"foul\":\"%s\",\"result\":\"%s\",\"winning\":%d,\"candidate\":%d}\n",
               playable, legal, fouls[foul], result_name(result), winning, candidate);
    }
    return ferror(stdin) ? 2 : 0;
}
