/* 行文本协议适配器：面向外部评测与自动对弈脚本，按单行命令交互并即时刷新输出。 */
#include "common.h"
#include <inttypes.h>
#include <string.h>

/* 以纯文本网格格式输出当前棋盘状态 */
static void show_position(const Game *game, FILE *output)
{
    int row, col;
    fprintf(output, "BOARD %d\n", game->board.size);
    for (row = 0; row < game->board.size; ++row) {
        for (col = 0; col < game->board.size; ++col) {
            Stone side = game->board.cells[row][col];
            fputc(side == STONE_BLACK ? 'X' : side == STONE_WHITE ? 'O' : '.', output);
        }
        fputc('\n', output);
    }
    fprintf(output, "END\n");
}

/* 协议主循环：响应 new/play/genmove/analyze/vcf/undo/status/show/info/stats/quit 命令 */
int text_protocol_run(Game *game, const SearchLimits *limits,
                      FILE *input, FILE *output, FILE *diagnostics)
{
    char buffer[COMMAND_CAPACITY];
    int read_status;
    SearchResult last_search;
    int have_search = 0;
    while ((read_status = read_command(input, buffer)) != 0) {
        char *tokens[4];
        int count;
        if (read_status < 0) {
            fprintf(output, "ERROR line_too_long\n");
            fflush(output);
            continue;
        }
        count = split_command(buffer, tokens, 4);
        if (count == 0) continue;
        if (count == 1 && strcmp(tokens[0], "quit") == 0) {
            fprintf(output, "BYE\n");
            fflush(output);
            return 0;
        } else if (count == 1 && strcmp(tokens[0], "info") == 0) {
            fprintf(output, "INFO name=gomoku version=0.7.1 stats=1 analyze=1 vcf=1\n");
        } else if (count == 1 && strcmp(tokens[0], "stats") == 0) {
            if (have_search) print_stats_line(&last_search, output, "STATS");
            else fprintf(output, "ERROR no_search\n");
        } else if (count == 1 && strcmp(tokens[0], "new") == 0) {
            int size = game->board.size;
            const RuleSet *rules = game->rules;
            game_init(game, size, rules);
            have_search = 0;
            fprintf(output, "OK new\n");
        } else if (count == 1 && strcmp(tokens[0], "status") == 0) {
            fprintf(output, "STATUS %s %s %d\n", stone_name(game->to_move),
                    result_name(game->result), game->board.move_count);
        } else if (count == 1 && strcmp(tokens[0], "show") == 0) {
            show_position(game, output);
        } else if (count == 1 && strcmp(tokens[0], "undo") == 0) {
            fprintf(output, game_undo(game) ? "OK undo\n" : "ERROR no_history\n");
            have_search = 0;
        } else if (count == 3 && strcmp(tokens[0], "play") == 0) {
            Move move;
            Stone side = game->to_move;
            PlayStatus status;
            if (!parse_integer(tokens[1], 1, game->board.size, &move.row) ||
                !parse_integer(tokens[2], 1, game->board.size, &move.col)) {
                fprintf(output, "ERROR invalid_coordinate\n");
            } else {
                --move.row;
                --move.col;
                status = game_play(game, move);
                if (status == PLAY_OK) have_search = 0;
                if (status == PLAY_GAME_OVER) fprintf(output, "ERROR game_over\n");
                else if (status == PLAY_ILLEGAL) fprintf(output, "ERROR illegal_move\n");
                else fprintf(output, "OK %s %d %d %s\n", stone_name(side), move.row + 1,
                             move.col + 1, result_name(game->result));
            }
        } else if (count == 1 && strcmp(tokens[0], "vcf") == 0) {
            VcfResult proof;
            AIStatus status = game->result != GAME_ONGOING ? AI_NO_MOVE :
                ai_find_vcf(&game->board, game->to_move, game->rules, limits, &proof);
            if (status == AI_NO_MOVE) fprintf(output, "ERROR game_over\n");
            else if (status != AI_OK) fprintf(output, "ERROR engine_failure\n");
            else {
                int i;
                fprintf(output, "VCF %s nodes=%" PRIu64 " length=%d", vcf_status_name(proof.status), proof.nodes, proof.length);
                for (i = 0; i < proof.length; ++i) fprintf(output, " %d %d", proof.line[i].row + 1, proof.line[i].col + 1);
                fputc('\n', output);
            }
        } else if (count == 1 && (strcmp(tokens[0], "genmove") == 0 || strcmp(tokens[0], "analyze") == 0)) {
            SearchResult result;
            AIStatus status;
            Stone side = game->to_move;
            int apply = strcmp(tokens[0], "genmove") == 0;
            if (game->result != GAME_ONGOING) fprintf(output, "ERROR game_over\n");
            else {
                status = ai_choose_move(&game->board, side, game->rules, limits, NULL, &result);
                if (status == AI_NO_MOVE) fprintf(output, "ERROR no_legal_move\n");
                else if (status != AI_OK || (apply && game_play(game, result.move) != PLAY_OK)) {
                    fprintf(output, "ERROR engine_failure\n");
                    fflush(output);
                    return 1;
                } else {
                    last_search = result;
                    have_search = 1;
                    fprintf(output, "%s %s %d %d %s\n", apply ? "MOVE" : "BEST", stone_name(side), result.move.row + 1,
                            result.move.col + 1, result_name(game->result));
                    print_search_stats(&result, diagnostics);
                }
            }
        } else fprintf(output, "ERROR unknown_command\n");
        fflush(output);
    }
    return ferror(input) ? 1 : 0;
}
