/* 交互适配层公共输入解析与棋盘/统计输出工具实现。 */
#include "common.h"
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* 从输入流安全读取一行命令；若超长则清空本行余下字符并返回 -1 */
int read_command(FILE *input, char *buffer)
{
    int ch;
    if (!fgets(buffer, COMMAND_CAPACITY, input)) return 0;
    if (strchr(buffer, '\n')) return 1;
    ch = fgetc(input);
    if (ch == EOF || ch == '\n') return 1;
    while (ch != EOF && ch != '\n') ch = fgetc(input);
    return -1;
}

/* 原地按空格、制表符和换行符分割命令字符串 */
int split_command(char *buffer, char **tokens, int capacity)
{
    int count = 0;
    char *token = strtok(buffer, " \t\r\n");
    while (token) {
        if (count == capacity) return capacity + 1;
        tokens[count++] = token;
        token = strtok(NULL, " \t\r\n");
    }
    return count;
}

/* 严格解析指定范围内的整数，拒绝非法尾缀字符 */
int parse_integer(const char *text, int minimum, int maximum, int *value)
{
    char *end;
    long parsed;
    errno = 0;
    parsed = strtol(text, &end, 10);
    if (errno || end == text || *end || parsed < minimum || parsed > maximum) return 0;
    *value = (int)parsed;
    return 1;
}

/* 以 1-based 数字坐标输出当前棋盘 */
void print_board(const Board *board, FILE *output)
{
    int row, col;
    fprintf(output, "    ");
    for (col = 0; col < board->size; ++col) fprintf(output, "%2d ", col + 1);
    fputc('\n', output);
    for (row = 0; row < board->size; ++row) {
        fprintf(output, "%2d  ", row + 1);
        for (col = 0; col < board->size; ++col) {
            Stone side = board->cells[row][col];
            fprintf(output, " %c ", side == STONE_BLACK ? 'X' : side == STONE_WHITE ? 'O' : '.');
        }
        fputc('\n', output);
    }
}

/* 输出默认前缀的搜索统计行 */
void print_search_stats(const SearchResult *result, FILE *output)
{
    print_stats_line(result, output, "search");
}

/* 格式化输出完整搜索统计信息；output 为 NULL 时跳过输出 */
void print_stats_line(const SearchResult *result, FILE *output, const char *prefix)
{
    if (!output) return; /* 已关闭统计输出 */
    fprintf(output, "%s depth=%d nodes=%" PRIu64 " elapsed_ms=%" PRIu64
                    " score=%d stop=%s tt_probes=%" PRIu64 " tt_hits=%" PRIu64
                    " tt_cutoffs=%" PRIu64 " cutoffs=%" PRIu64 " threat_checks=%" PRIu64
                    " eval_calls=%" PRIu64 " line_updates=%" PRIu64 " generated=%" PRIu64
                    " vcf_nodes=%" PRIu64 " vcf=%s tt_bytes=%zu"
                    " fast_win_checks=%" PRIu64 " vcf_candidates=%" PRIu64
                    " vcf_filtered=%" PRIu64 " vcf_attack_checks=%" PRIu64
                    " kept_fours=%" PRIu64 " verify_rejections=%d"
                    " vct_nodes=%" PRIu64 " vct_rejections=%d seldepth=%d\n", prefix,
            result->completed_depth, result->nodes, result->elapsed_ms, result->score,
            search_stop_name(result->stop), result->tt_probes, result->tt_hits, result->tt_cutoffs,
            result->beta_cutoffs, result->threat_checks, result->eval_calls, result->line_updates,
            result->generated_moves, result->vcf_nodes, vcf_status_name(result->vcf_status), result->tt_bytes,
            result->fast_win_checks, result->vcf_candidates, result->vcf_filtered, result->vcf_attack_checks,
            result->kept_fours, result->verify_rejections, result->vct_nodes, result->vct_rejections,
            result->seldepth);
    fflush(output);
}
