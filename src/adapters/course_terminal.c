#include "common.h"
#include <ctype.h>
#include <string.h>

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

/* Match score: party 0 is the human (or player A), party 1 the AI (or B).
 * banked holds finished games already put away by new/swap; the game on the
 * board counts only while it is over, so undoing its last move retracts it. */
typedef struct { int banked[2]; Stone first_side; } Match;

static int party_of_winner(const Match *match, GameResult result)
{
    Stone winner = result_winner(result);
    return winner == STONE_EMPTY ? -1 : winner == match->first_side ? 0 : 1;
}

static void bank_game(Match *match, const Game *game)
{
    int party = party_of_winner(match, game->result);
    if (party >= 0) ++match->banked[party];
}

static void restart(Game *game, uint64_t *thinking, unsigned char *ai_move, int *foul_end)
{
    int size = game->board.size;
    const RuleSet *rules = game->rules;
    game_init(game, size, rules);
    memset(thinking, 0, GOMOKU_MAX_CELLS * sizeof(*thinking));
    memset(ai_move, 0, GOMOKU_MAX_CELLS * sizeof(*ai_move));
    *foul_end = 0;
}

int course_terminal_run(Game *game, const SearchLimits *limits, Stone human_side,
                        int two_humans, FILE *input, FILE *output, FILE *diagnostics)
{
    uint64_t thinking[GOMOKU_MAX_CELLS] = {0};
    unsigned char ai_move[GOMOKU_MAX_CELLS] = {0};
    Match match = {{0, 0}, STONE_BLACK};
    int foul_end = 0;
    match.first_side = two_humans ? STONE_BLACK : human_side;
    fprintf(output, "Gomoku 0.7.0 | %dx%d | %s | X=black O=white; x/o=last move\n",
            game->board.size, game->board.size, game->rules->name);
    if (two_humans) fputs("Two human players.\n", output);
    else fprintf(output, "You are %s.\nEvaluation: %s.\n", stone_name(human_side),
                 limits->use_nn ? "network" : "classic");
    fputs("Enter a coordinate such as H8. Commands: undo, new, swap, resign, help, quit.\n", output);
    for (;;) {
        char buffer[COMMAND_CAPACITY], *tokens[2];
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
            fprintf(output, "RESULT %s moves=%d\nEnter new, undo, or quit.\n",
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
        count = split_command(buffer, tokens, 2);
        if (!count) continue;
        if (count != 1) { fputs("Expected one coordinate, e.g. H8.\n", output); continue; }
        if (strcmp(tokens[0], "quit") == 0) return 0;
        if (strcmp(tokens[0], "help") == 0) {
            fputs("Columns A..O left to right; rows 1..15 bottom to top. H8 is the center.\n"
                  "Lowercase coordinates are accepted. undo retracts a round (one move in two-player mode).\n"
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
