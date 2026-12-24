/* 通用调试终端适配器：支持 1-based 数字行列输入，用于人机调试与 AI 自我对弈。 */
#include "common.h"
#include <string.h>

/* 主交互循环：human_side 为 STONE_EMPTY 时双方均由 AI 轮流执棋 */
int terminal_run(Game *game, const SearchLimits *limits, Stone human_side,
                 FILE *input, FILE *output, FILE *diagnostics)
{
    fprintf(output, "Gomoku 0.7.1 | %dx%d | %s | X=black O=white\n",
            game->board.size, game->board.size, game->rules->name);
    if (human_side != STONE_EMPTY)
        fprintf(output, "You are %s. Enter: row col (1-based), undo, new, help, quit.\n",
                stone_name(human_side));
    for (;;) {
        print_board(&game->board, output);
        if (game->result != GAME_ONGOING) {
            fprintf(output, "RESULT %s moves=%d\n", result_name(game->result), game->board.move_count);
            fflush(output);
            return 0;
        }
        if (game->to_move != human_side) {
            SearchResult result;
            Stone side = game->to_move;
            AIStatus status = ai_choose_move(&game->board, side, game->rules, limits, NULL, &result);
            if (status == AI_NO_MOVE) {
                game->result = rules_no_moves_result(game->rules, &game->board, side);
                continue;
            }
            if (status != AI_OK || game_play(game, result.move) != PLAY_OK) {
                /* 异常错误始终输出，不受统计开关隐藏 */
                fprintf(diagnostics ? diagnostics : stderr, "Engine could not provide a legal move (status=%d).\n", status);
                return 1;
            }
            fprintf(output, "AI %s: %d %d\n", stone_name(side), result.move.row + 1, result.move.col + 1);
            print_search_stats(&result, diagnostics);
        } else {
            char buffer[COMMAND_CAPACITY], *tokens[3];
            int count, read_status;
            Move move;
            fprintf(output, "%s > ", stone_name(game->to_move));
            fflush(output);
            read_status = read_command(input, buffer);
            if (read_status == 0) return ferror(input) ? 1 : 0;
            if (read_status < 0) { fprintf(output, "Command too long.\n"); continue; }
            count = split_command(buffer, tokens, 3);
            if (count == 0) continue;
            if (count == 1 && strcmp(tokens[0], "quit") == 0) return 0;
            if (count == 1 && strcmp(tokens[0], "help") == 0) {
                fprintf(output, "Enter row col in 1..%d. undo retracts one human/AI round.\n",
                        game->board.size);
                continue;
            }
            if (count == 1 && strcmp(tokens[0], "new") == 0) {
                int size = game->board.size;
                const RuleSet *rules = game->rules;
                game_init(game, size, rules);
                continue;
            }
            if (count == 1 && strcmp(tokens[0], "undo") == 0) {
                if (!game_undo(game)) fprintf(output, "No moves to undo.\n");
                else if (game->to_move != human_side) game_undo(game);
                continue;
            }
            if (count == 2 && parse_integer(tokens[0], 1, game->board.size, &move.row) &&
                parse_integer(tokens[1], 1, game->board.size, &move.col)) {
                --move.row;
                --move.col;
                if (game_play(game, move) != PLAY_OK) fprintf(output, "Illegal move.\n");
            } else fprintf(output, "Expected row col, undo, new, help, or quit.\n");
        }
    }
}
