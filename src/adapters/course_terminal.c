/* 课程标准控制台适配器：
 * 支持 A1-O15 字母数字坐标、末手小写高亮、AI 计时与 3 秒超时判负、
 * 一盘两局换边计分、任意步悔棋，以及棋谱保存、加载与交互式多步复盘。 */
#include "common.h"
#include <ctype.h>
#include <string.h>

/* 解析字母列（A-O）加数字行（1-15）格式的坐标为内部 0-based 坐标 */
static int parse_coordinate(const char *text, int size, Move *move)
{
    const char *p;
    int col = toupper((unsigned char)text[0]) - 'A', row;
    if (col < 0 || col >= size || !text[1]) return 0;
    for (p = text + 1; *p; ++p) if (*p < '0' || *p > '9') return 0;
    if (!parse_integer(text + 1, 1, size, &row)) return 0;
    move->row = row - 1;
    move->col = col;
    return 1;
}

/* 以 ASCII 网格绘制 15x15 棋盘，行号自下而上递增，末手用小写 x/o 标出 */
static void display(const Game *game, FILE *output)
{
    int row, col;
    Move last = game->history_count ? game->history[game->history_count - 1] : move_none();
    fputc('\n', output);
    for (row = game->board.size - 1; row >= 0; --row) {
        fprintf(output, "%2d ", row + 1);
        for (col = 0; col < game->board.size; ++col) {
            Move move = {row, col};
            Stone side = board_at(&game->board, move);
            char symbol = side == STONE_BLACK ? 'X' : side == STONE_WHITE ? 'O' : '+';
            if (move_equal(move, last)) symbol = side == STONE_BLACK ? 'x' : 'o';
            fprintf(output, "%c%s", symbol, col + 1 == game->board.size ? "\n" : "--");
        }
        if (row) {
            fputs("   ", output);
            for (col = 0; col < game->board.size; ++col)
                fputs(col + 1 == game->board.size ? "|\n" : "|  ", output);
        }
    }
    fputs("   ", output);
    for (col = 0; col < game->board.size; ++col) fprintf(output, "%c  ", 'A' + col);
    fputc('\n', output);
    if (last.row >= 0) fprintf(output, "Last move: %s %c%d (lowercase mark)\n",
        stone_name(board_at(&game->board, last)), 'A' + last.col, last.row + 1);
}

/* 系列赛比分统计：party 0 代表玩家（或双人模式甲方 A），party 1 代表 AI（或乙方 B）。
 * banked 仅保存通过 new/swap 结算归档的历史局比分；当前盘胜负在终局时动态计入，
 * 因此终局后执行 undo 悔棋可自动撤销当盘得分。 */
typedef struct { int banked[2]; Stone first_side; } Match;

/* 根据终局结果与本局先手颜色返回胜方阵营编号（0 或 1），未分胜负返回 -1 */
static int party_of_winner(const Match *match, GameResult result)
{
    Stone winner = result_winner(result);
    return winner == STONE_EMPTY ? -1 : winner == match->first_side ? 0 : 1;
}

/* 将已结束的当前盘胜负记入系列赛已结算比分 */
static void bank_game(Match *match, const Game *game)
{
    int party = party_of_winner(match, game->result);
    if (party >= 0) ++match->banked[party];
}

/* 重置棋盘、每步 AI 计时数组及禁手终局标记，开始新的一局 */
static void restart(Game *game, uint64_t *thinking, unsigned char *ai_move, int *foul_end)
{
    int size = game->board.size;
    const RuleSet *rules = game->rules;
    game_init(game, size, rules);
    memset(thinking, 0, GOMOKU_MAX_CELLS * sizeof(*thinking));
    memset(ai_move, 0, GOMOKU_MAX_CELLS * sizeof(*ai_move));
    *foul_end = 0;
}

/* 将当前对局保存为纯文本棋谱文件（记录版本、尺寸、规则名、结果与完整着法序列） */
static int save_record_file(const Game *game, const char *path, FILE *output)
{
    FILE *fp = fopen(path, "w");
    int i;
    if (!fp) {
        fprintf(output, "Failed to save record to %s.\n", path);
        return 0;
    }
    fprintf(fp, "GOMOKU_RECORD 1\n");
    fprintf(fp, "SIZE %d\n", game->board.size);
    fprintf(fp, "RULES %s\n", game->rules->name);
    fprintf(fp, "RESULT %s\n", result_name(game->result));
    fprintf(fp, "MOVES %d\n", game->history_count);
    for (i = 0; i < game->history_count; ++i) {
        Move m = game->history[i];
        fprintf(fp, "%c%d%c", 'A' + m.col, m.row + 1,
                (i + 1 == game->history_count || (i + 1) % 15 == 0) ? '\n' : ' ');
    }
    if (ferror(fp) || fclose(fp) != 0) {
        fprintf(output, "Failed to write record to %s.\n", path);
        return 0;
    }
    fprintf(output, "Saved %d move(s) to %s.\n", game->history_count, path);
    return 1;
}

/* 从纯文本棋谱文件读取并校验全部着法；校验通过后才输出至 loaded，保证加载失败不破坏原棋盘 */
static int load_record_file(const char *path, int expected_size, const RuleSet *rules,
                            Game *loaded, int *out_foul_end, FILE *output)
{
    FILE *fp = fopen(path, "r");
    char header[32], key[32], text[64];
    int version = 0, size = 0, move_count = 0, i, foul_end = 0;
    Game temp;
    if (!fp) {
        fprintf(output, "Failed to open record: %s.\n", path);
        return 0;
    }
    if (fscanf(fp, "%31s %d", header, &version) != 2 ||
        strcmp(header, "GOMOKU_RECORD") != 0 || version != 1) {
        fprintf(output, "Invalid record header in %s.\n", path);
        fclose(fp);
        return 0;
    }
    if (fscanf(fp, "%31s %d", key, &size) != 2 || strcmp(key, "SIZE") != 0 || size != expected_size) {
        fprintf(output, "Record board size does not match current %dx%d board.\n", expected_size, expected_size);
        fclose(fp);
        return 0;
    }
    if (fscanf(fp, "%31s %63s", key, text) != 2 || strcmp(key, "RULES") != 0) {
        fprintf(output, "Invalid record rules metadata in %s.\n", path);
        fclose(fp);
        return 0;
    }
    if (fscanf(fp, "%31s %63s", key, text) != 2 || strcmp(key, "RESULT") != 0) {
        fprintf(output, "Invalid record result metadata in %s.\n", path);
        fclose(fp);
        return 0;
    }
    if (fscanf(fp, "%31s %d", key, &move_count) != 2 || strcmp(key, "MOVES") != 0 ||
        move_count < 0 || move_count > expected_size * expected_size) {
        fprintf(output, "Invalid move count in %s.\n", path);
        fclose(fp);
        return 0;
    }
    if (!game_init(&temp, expected_size, rules)) {
        fclose(fp);
        return 0;
    }
    for (i = 0; i < move_count; ++i) {
        Move move;
        int legal;
        if (fscanf(fp, "%63s", text) != 1 || !parse_coordinate(text, expected_size, &move)) {
            fprintf(output, "Invalid move coordinate at step %d in %s.\n", i + 1, path);
            fclose(fp);
            return 0;
        }
        legal = rules_is_legal(rules, &temp.board, move, temp.to_move);
        if (game_play(&temp, move) != PLAY_OK) {
            fprintf(output, "Illegal move %s at step %d in %s.\n", text, i + 1, path);
            fclose(fp);
            return 0;
        }
        foul_end = !legal;
    }
    if (fscanf(fp, "%63s", text) == 1) {
        fprintf(output, "Unexpected trailing data in %s.\n", path);
        fclose(fp);
        return 0;
    }
    fclose(fp);
    *loaded = temp;
    if (out_foul_end) *out_foul_end = foul_end;
    return 1;
}

/* 在只读复盘视图上从空盘重演至指定手数 target_step */
static void replay_seek(Game *view, int size, const RuleSet *rules,
                        const Move *moves, int target_step)
{
    int i;
    game_init(view, size, rules);
    for (i = 0; i < target_step; ++i) game_play(view, moves[i]);
}

/* 按编号与黑白棋色打印完整着法列表，并用星号标出当前停留步数 */
static void replay_print_moves(const Move *moves, int total, int current_step, FILE *output)
{
    int i;
    fprintf(output, "Move list (%d total, current=%d):\n", total, current_step);
    for (i = 0; i < total; ++i) {
        Stone side = (i % 2 == 0) ? STONE_BLACK : STONE_WHITE;
        fprintf(output, "%s%d.%c:%c%d%s",
                (i + 1 == current_step) ? "*" : " ",
                i + 1, side == STONE_BLACK ? 'B' : 'W',
                'A' + moves[i].col, moves[i].row + 1,
                (i + 1 == total || (i + 1) % 8 == 0) ? "\n" : "  ");
    }
}

/* 交互式只读复盘子循环：支持前进、后退、任意步跳转、着法列表查看与无损退出 */
static int replay_session(int size, const RuleSet *rules, const Move *moves, int total,
                          const char *source_label, FILE *input, FILE *output)
{
    Game view;
    int step = 0, need_display = 1;
    if (total <= 0) {
        fputs("No moves to replay.\n", output);
        return 1;
    }
    replay_seek(&view, size, rules, moves, 0);
    fprintf(output, "Entering replay (%s, %d move(s)). Commands: next/n, prev/p, goto <k>, start, end, list, help, exit/q.\n",
            source_label, total);
    for (;;) {
        char buffer[COMMAND_CAPACITY], *tokens[3];
        int read_status, count;
        if (need_display) {
            display(&view, output);
            fprintf(output, "Replay: step %d/%d | status=%s\n", step, total, result_name(view.result));
            need_display = 0;
        }
        fprintf(output, "replay [%d/%d] > ", step, total);
        fflush(output);
        read_status = read_command(input, buffer);
        if (read_status == 0) return 0;
        if (read_status < 0) { fputs("Command too long.\n", output); continue; }
        count = split_command(buffer, tokens, 3);
        if (count == 0 || (count == 1 && (strcmp(tokens[0], "next") == 0 || strcmp(tokens[0], "n") == 0))) {
            if (step < total) {
                game_play(&view, moves[step++]);
                need_display = 1;
            } else {
                fputs("Already at the last move.\n", output);
            }
        } else if (count == 1 && (strcmp(tokens[0], "prev") == 0 || strcmp(tokens[0], "p") == 0)) {
            if (step > 0) {
                game_undo(&view);
                --step;
                need_display = 1;
            } else {
                fputs("Already at the start.\n", output);
            }
        } else if (count == 1 && strcmp(tokens[0], "start") == 0) {
            step = 0;
            replay_seek(&view, size, rules, moves, step);
            need_display = 1;
        } else if (count == 1 && strcmp(tokens[0], "end") == 0) {
            step = total;
            replay_seek(&view, size, rules, moves, step);
            need_display = 1;
        } else if (count == 1 && strcmp(tokens[0], "list") == 0) {
            replay_print_moves(moves, total, step, output);
        } else if (count == 1 && strcmp(tokens[0], "help") == 0) {
            fputs("Replay commands: next/n (or Enter), prev/p, goto <0..N>, start, end, list, exit/q.\n", output);
        } else if (count == 1 && (strcmp(tokens[0], "exit") == 0 || strcmp(tokens[0], "q") == 0 ||
                                  strcmp(tokens[0], "quit") == 0)) {
            fputs("Exited replay.\n", output);
            return 1;
        } else if (count == 2 && strcmp(tokens[0], "goto") == 0) {
            int target = 0;
            if (!parse_integer(tokens[1], 0, total, &target)) {
                fprintf(output, "Invalid step. Enter a number in 0..%d.\n", total);
            } else {
                step = target;
                replay_seek(&view, size, rules, moves, step);
                need_display = 1;
            }
        } else {
            fputs("Unknown replay command. Enter next/n, prev/p, goto <k>, start, end, list, help, or exit/q.\n", output);
        }
    }
}

/* 课程人机与双人终端主循环：处理棋盘展示、AI 思考计时、命令解析及棋谱管理 */
int course_terminal_run(Game *game, const SearchLimits *limits, Stone human_side,
                        int two_humans, FILE *input, FILE *output, FILE *diagnostics)
{
    uint64_t thinking[GOMOKU_MAX_CELLS] = {0};
    unsigned char ai_move[GOMOKU_MAX_CELLS] = {0};
    Match match = {{0, 0}, STONE_BLACK};
    int foul_end = 0;
    match.first_side = two_humans ? STONE_BLACK : human_side;
    fprintf(output, "Gomoku 0.7.1 | %dx%d | %s | X=black O=white; x/o=last move\n",
            game->board.size, game->board.size, game->rules->name);
    if (two_humans) fputs("Two human players.\n", output);
    else fprintf(output, "You are %s.\nEvaluation: %s.\n", stone_name(human_side),
                 limits->use_nn ? "network" : "classic");
    fputs("Enter a coordinate such as H8. Commands: undo, new, swap, save, load, replay, resign, help, quit.\n", output);
    for (;;) {
        char buffer[COMMAND_CAPACITY], *tokens[3];
        int read_status, count;
        Move move;
        display(game, output);
        {
            int score[2], party = party_of_winner(&match, game->result);
            score[0] = match.banked[0];
            score[1] = match.banked[1];
            if (party >= 0) ++score[party];
            fprintf(output, two_humans ? "Match: A %d - %d B\n" : "Match: You %d - %d AI\n", score[0], score[1]);
        }
        if (game->result != GAME_ONGOING) {
            if (game->result == GAME_WHITE_WIN && board_is_full(&game->board) && !foul_end)
                fputs("Board full: counted as a white win.\n", output);
            fprintf(output, "RESULT %s moves=%d\nEnter new, undo, save, replay, or quit.\n",
                    result_name(game->result), game->board.move_count);
        } else if (!two_humans && game->to_move != human_side) {
            SearchResult result;
            AIStatus status;
            Stone side = game->to_move;
            uint64_t start, elapsed, total = 0, longest = 0;
            int i, moves = 0, index = game->history_count;
            fprintf(output, "%s (AI) thinking...\n", stone_name(side));
            fflush(output);
            start = limits->now_ms(limits->clock_context);
            status = ai_choose_move(&game->board, side, game->rules, limits, NULL, &result);
            if (status == AI_OK && rules_is_legal(game->rules, &game->board, result.move, side)) {
                if (game_play(game, result.move) != PLAY_OK) status = AI_INVALID_ARGUMENT;
            } else if (status == AI_OK) status = AI_INVALID_ARGUMENT;
            elapsed = limits->now_ms(limits->clock_context) - start;
            if (status == AI_NO_MOVE) {
                game->result = rules_no_moves_result(game->rules, &game->board, side);
                fprintf(output, "No legal AI move: %s.\n", result_name(game->result));
                continue;
            }
            if (status != AI_OK) {
                fprintf(output, "AI could not provide a legal move (status=%d); %s loses.\n", status, stone_name(side));
                game->result = side == STONE_BLACK ? GAME_WHITE_WIN : GAME_BLACK_WIN;
                continue;
            }
            thinking[index] = elapsed;
            ai_move[index] = 1;
            for (i = 0; i < game->history_count; ++i) if (ai_move[i]) {
                total += thinking[i];
                if (thinking[i] > longest) longest = thinking[i];
                ++moves;
            }
            fprintf(output, "AI %s: %c%d\nThinking: %.2f s | Average: %.2f s | Max: %.2f s | AI moves: %d\n",
                    stone_name(side), 'A' + result.move.col, result.move.row + 1,
                    (double)elapsed / 1000.0, (double)total / (1000.0 * moves), (double)longest / 1000.0, moves);
            print_search_stats(&result, diagnostics);
            if (elapsed > 3000) {
                fprintf(output, "AI exceeded the 3 s limit; %s loses.\n", stone_name(side));
                game->result = side == STONE_BLACK ? GAME_WHITE_WIN : GAME_BLACK_WIN;
            }
            continue;
        }
        fprintf(output, "%s > ", game->result == GAME_ONGOING ? stone_name(game->to_move) : "game over");
        fflush(output);
        read_status = read_command(input, buffer);
        if (read_status == 0) return ferror(input) ? 1 : 0;
        if (read_status < 0) { fputs("Command too long.\n", output); continue; }
        count = split_command(buffer, tokens, 3);
        if (!count) continue;
        if (strcmp(tokens[0], "save") == 0) {
            if (count != 2) fputs("Usage: save <file>\n", output);
            else save_record_file(game, tokens[1], output);
            continue;
        }
        if (strcmp(tokens[0], "load") == 0) {
            Game loaded;
            int loaded_foul = 0;
            if (count != 2) { fputs("Usage: load <file>\n", output); continue; }
            if (load_record_file(tokens[1], game->board.size, game->rules, &loaded, &loaded_foul, output)) {
                *game = loaded;
                memset(thinking, 0, GOMOKU_MAX_CELLS * sizeof(*thinking));
                memset(ai_move, 0, GOMOKU_MAX_CELLS * sizeof(*ai_move));
                foul_end = loaded_foul;
                fprintf(output, "Loaded %d move(s) from %s.\n", game->history_count, tokens[1]);
            }
            continue;
        }
        if (strcmp(tokens[0], "replay") == 0) {
            if (count == 1) {
                if (!replay_session(game->board.size, game->rules, game->history, game->history_count,
                                    "current game", input, output))
                    return ferror(input) ? 1 : 0;
            } else if (count == 2) {
                Game loaded;
                if (load_record_file(tokens[1], game->board.size, game->rules, &loaded, NULL, output)) {
                    if (!replay_session(loaded.board.size, loaded.rules, loaded.history, loaded.history_count,
                                        tokens[1], input, output))
                        return ferror(input) ? 1 : 0;
                }
            } else {
                fputs("Usage: replay [file]\n", output);
            }
            continue;
        }
        if (count != 1) { fputs("Expected one coordinate, e.g. H8.\n", output); continue; }
        if (strcmp(tokens[0], "quit") == 0) return 0;
        if (strcmp(tokens[0], "help") == 0) {
            fputs("Columns A..O left to right; rows 1..15 bottom to top. H8 is the center.\n"
                  "Lowercase coordinates are accepted. undo retracts a round (one move in two-player mode).\n"
                  "save <file> writes the game record; load <file> restores a saved game.\n"
                  "replay [file] steps through the current game or a saved record without altering the board.\n"
                  "new restarts and resets timing; resign concedes; quit exits.\n"
                  "swap starts the next game of the match with colours exchanged; a finished game is scored first.\n", output);
            continue;
        }
        if (strcmp(tokens[0], "new") == 0 || strcmp(tokens[0], "swap") == 0) {
            bank_game(&match, game);
            if (strcmp(tokens[0], "swap") == 0) {
                match.first_side = stone_other(match.first_side);
                if (two_humans) fprintf(output, "A is %s, B is %s.\n", stone_name(match.first_side),
                                        stone_name(stone_other(match.first_side)));
                else {
                    human_side = match.first_side;
                    fprintf(output, "You are %s.\n", stone_name(human_side));
                }
            }
            restart(game, thinking, ai_move, &foul_end);
            continue;
        }
        if (strcmp(tokens[0], "undo") == 0) {
            if (!game_undo(game)) { fputs("No moves to undo.\n", output); continue; }
            foul_end = 0;
            ai_move[game->history_count] = 0;
            if (!two_humans && game->to_move != human_side && game_undo(game))
                ai_move[game->history_count] = 0;
            continue;
        }
        if (game->result != GAME_ONGOING) { fputs("Game over. Enter new, undo, or quit.\n", output); continue; }
        if (strcmp(tokens[0], "resign") == 0) {
            fprintf(output, "%s resigns.\n", stone_name(game->to_move));
            game->result = game->to_move == STONE_BLACK ? GAME_WHITE_WIN : GAME_BLACK_WIN;
            continue;
        }
        if (parse_coordinate(tokens[0], game->board.size, &move)) {
            int legal = rules_is_legal(game->rules, &game->board, move, game->to_move);
            if (game_play(game, move) != PLAY_OK)
                fputs("Illegal placement: check occupied points and opening restrictions.\n", output);
            else if (!legal) { fputs("Forbidden move. Black loses.\n", output); foul_end = 1; }
        } else fputs("Invalid coordinate. Enter a letter followed by a number, e.g. H8.\n", output);
    }
}
