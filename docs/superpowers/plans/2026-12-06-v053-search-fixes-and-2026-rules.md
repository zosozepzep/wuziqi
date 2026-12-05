# v0.5.3 搜索修复与 2026 规则适配 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 修掉弈心败局暴露的三个搜索问题，适配今年的比赛规则（平局计白胜、每步 3 秒、一盘两局），通过对局验收后冻结为保底参赛版本 v0.5.3。

**Architecture:** 不改分层。规则变化落在 `rules/course_rules.c` 和课程终端；搜索变化落在 `ai/evaluate.c`（窗口式棋型识别）和 `ai/search.c`（成四着法免截断、必胜分数复核）。每项搜索改动由 `SearchLimits` 里的一个 0/1 开关控制，默认开启，关闭后行为与 v0.5.2 相同。评测工具增加并行对局和平局计分选项。

**Tech Stack:** C99（MinGW-w64 gcc 15.2，CMake + Ninja），Python 3.13（仅评测和测试），CTest。

**Spec:** `docs/superpowers/specs/2026-12-05-nn-eval-rl-design.md` 的 5.1、5.2 节和第 7、9 节中与 v0.5.3 有关的部分。v0.6（网络推理）和 v0.7（强化学习）各自另写计划，在 v0.5.3 冻结并拿到笔记本测速结果之后写。

## Global Constraints

- 参赛程序是 C99，`CMAKE_C_EXTENSIONS OFF`，编译选项 `-Wall -Wextra -Wpedantic -Wshadow` 下不新增警告。运行时不依赖 Python、网络或第三方库。
- freestyle 和 exact-five 规则的行为不变。
- 每项搜索改动保留开关。三个开关全部关闭时，固定深度搜索的落点和分数与 v0.5.2 相同。
- 课程模式单步预算：`--time-ms` 允许 1 到 2800，默认 2500，判负线 3000 ms。
- 现有 14 组 CTest 全部通过。断言因规则变化而需要修改时，只改与该规则直接相关的断言。
- 构建与测试命令（下文称"全量测试"）：

  ```bash
  cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build && ctest --test-dir build --output-on-failure
  ```

- 不提交 `build*/`、`experiments/results/`、`enemy/`。提交信息末尾加 `Co-Authored-By: Claude Fable 5.2 <noreply@anthropic.com>`。
- 计时对局并行数不超过 4，计时评测期间不在这台机器上跑其他重负载。

## Review Focus

规格隐含、但各任务的常规测试不会自然覆盖的情况。每条的测试已写进对应任务。

1. 复核后重新搜索可能把一步拖过时间预算。预期：总用时仍受 `time_limit_ms` 约束（任务 5）。
2. 复核把根节点着法全部排除，或只有一个合法着法。预期：仍返回一个合法着法，分数为负（任务 5）。
3. 第 225 手黑棋恰好成五。预期：黑胜，不是"平局计白胜"（任务 1）。
4. 对局进行中输入 `swap`。预期：未结束的一局不计分，双方换色开新局（任务 2）。
5. 旧棋谱没有平局计分字段。预期：`validate_record` 对它们的判断不变（任务 1）。

## 文件结构

| 文件 | 变化 | 职责 |
| --- | --- | --- |
| `include/gomoku/course_rules.h`、`src/rules/course_rules.c` | 改 | `CourseRuleConfig.plain_draw`，满盘结果 |
| `src/main.c` | 改 | 新选项、课程模式时间范围、`bench` 模式、版本号 |
| `src/adapters/course_terminal.c` | 改 | 3 秒判负、最大用时、`swap` 和比分 |
| `include/gomoku/evaluate.h`、`src/ai/evaluate.c` | 改 | 窗口式排序分数、成四判断 |
| `include/gomoku/ai.h`、`src/ai/search.c` | 改 | 三个开关、免截断、复核与根节点排除 |
| `src/ai/position.h`、`src/ai/position.c` | 改 | `position_move_order()` 按开关选择排序函数 |
| `src/ai/vcf.c` | 改 | 改用 `position_move_order()` |
| `src/ai/transposition.c`、`.h` | 改 | `tt_clear()` |
| `src/adapters/bench.c` | 新 | 固定局面测速，供笔记本使用 |
| `tests/position_probe.c`、`tools/tactics.py` | 改 | 透传新开关 |
| `tests/test_ordering.c` | 新 | 窗口排序和成四判断 |
| `tests/test_diagnostics.py` | 新 | 两个弈心败局的验收 |
| `tools/arena.py`、`tools/game_record.py` | 改 | `--jobs`、`draw_white_wins` |
| `docs/VALIDATION_V053.md` | 新 | 验收结果 |

---

### Task 1: 平局计白方胜

**Files:**
- Modify: `include/gomoku/course_rules.h`, `src/rules/course_rules.c`, `src/main.c`, `tests/position_probe.c`, `tests/rules_probe.c`
- Modify: `tools/arena.py`, `tools/game_record.py`
- Test: `tests/test_course_rules.c`, `tests/test_tools.py`

**Interfaces:**
- Produces: `typedef struct { int center_first; WhiteOpening white_opening; int plain_draw; } CourseRuleConfig;`。`plain_draw == 0`（默认）时满盘记为 `GAME_WHITE_WIN`，`1` 时记为 `GAME_DRAW`。
- Produces: 命令行 `--draw-rule white|draw`（仅 course2025，默认 `white`）。
- Produces: arena 配置顶层键 `"draw_white_wins": true|false`（默认 `false`），棋谱记录同名字段。

- [ ] **Step 1: 写失败的 C 测试**，加到 `tests/test_course_rules.c` 并在 `main()` 里调用。

```c
static void test_full_board_counts_for_white(void)
{
    CourseRuleConfig white_wins = {0, WHITE_OPEN_ANY, 0}, plain = {0, WHITE_OPEN_ANY, 1};
    RuleSet a = rules_course2025(&white_wins), b = rules_course2025(&plain), c = rules_course2025(NULL);
    Board full = full_board_without_line();   /* reuse the existing 225-stone fixture */
    Move last = last_move_of(&full);
    CHECK(rules_after_move(&a, &full, last) == GAME_WHITE_WIN);
    CHECK(rules_position_result(&a, &full) == GAME_WHITE_WIN);
    CHECK(rules_no_moves_result(&a, &full, STONE_BLACK) == GAME_WHITE_WIN);
    CHECK(rules_after_move(&b, &full, last) == GAME_DRAW);
    CHECK(rules_position_result(&b, &full) == GAME_DRAW);
    CHECK(rules_after_move(&c, &full, last) == GAME_WHITE_WIN);   /* default config */
}
```

`full_board_without_line()` 和 `last_move_of()` 是对文件里现有 225 格满盘夹具的小封装；现有满盘测试里期望 `GAME_DRAW` 的断言改为使用 `plain_draw = 1` 的配置。

再加一条 Review Focus 3 的测试：构造一个 224 子、没有任何五连的局面，黑棋第 225 手恰好成五，断言默认配置下 `rules_after_move` 返回 `GAME_BLACK_WIN`。

- [ ] **Step 2: 运行，确认失败**

Run: `cmake --build build && ctest --test-dir build -R course_rules --output-on-failure`
Expected: 编译失败，`CourseRuleConfig` 没有第三个成员。

- [ ] **Step 3: 实现规则层**

`after_move`、`position_result`、`no_moves_result` 在棋盘已满且没有胜线时，按 `config->plain_draw` 返回 `GAME_DRAW` 或 `GAME_WHITE_WIN`。五连和禁手的判断顺序不变。`rules_course2025(NULL)` 的默认配置为 `{1, WHITE_OPEN_ANY, 0}`。把仓库里所有 `CourseRuleConfig` 初始化式补成三个成员（`grep -rn "CourseRuleConfig" src tests`）。`tests/rules_probe.c` 使用 `plain_draw = 1`，让它与 Python 裁判的对拍保持原样。

- [ ] **Step 4: 加命令行选项**

`src/main.c`：`--draw-rule white|draw` 写入 `course_config.plain_draw`，并和 `--center-first` 一样置 `opening_option = 1`（非课程规则下使用时报错退出 2）。`usage()` 加一行说明。`tests/position_probe.c` 和 `tests/candidate_probe.c` 只补全初始化式，使用默认的白胜计分，不加参数。

- [ ] **Step 5: 写失败的 Python 测试**，加到 `tests/test_tools.py`。

```python
def test_draw_white_wins_scoring(self):
    from arena import final_result
    self.assertEqual(final_result("draw", "a", "b", False), "draw")
    self.assertEqual(final_result("draw", "a", "b", True), "b_win")
    self.assertEqual(final_result("black_win", "a", "b", True), "a_win")
    self.assertEqual(final_result("white_win", "b", "a", False), "a_win")

def test_engine_outcome_tolerates_draw_rule(self):
    from arena import outcome_matches
    self.assertTrue(outcome_matches("white_win", "draw", True))
    self.assertFalse(outcome_matches("white_win", "draw", False))
    self.assertTrue(outcome_matches("draw", "draw", True))      # frozen v0.5.2 still says draw
    self.assertFalse(outcome_matches("black_win", "draw", True))
```

再加 Review Focus 5 的测试：取一条现有测试里已经通过 `validate_record` 的记录，不加新字段，断言仍然通过；把它改造成满盘和棋且 `"draw_white_wins": True`、`"result"` 为白方引擎获胜的记录，断言通过；同一记录去掉该字段，断言抛 `ValueError`。

- [ ] **Step 6: 实现 arena 和棋谱校验**

`tools/arena.py`：
- `final_result(board_result: str, black: str, white: str, draw_white_wins: bool) -> str`，返回 `"a_win"`、`"b_win"` 或 `"draw"`。
- `outcome_matches(engine_outcome: str, referee_result: str, draw_white_wins: bool) -> bool`。
- `run_game` 用这两个函数替换现有的直接比较和结果赋值（包括开局和落子确认里的 `expected_play` 比较）。记录里写入 `"draw_white_wins"`。
- Python 裁判 `course_referee.py` 不改，满盘仍返回 `"draw"`，这样旧开局文件、旧棋谱和局面摘要都不变。

`tools/game_record.py` 的 `validate_record`：`termination == "normal"` 且盘面结果为 `"draw"` 且记录带 `draw_white_wins` 为真时，期望结果是 `record["white"] + "_win"`。

- [ ] **Step 7: 全量测试，确认通过**

- [ ] **Step 8: Commit**

```bash
git add -A && git commit -m "Count a full board as a white win under course rules"
```

---

### Task 2: 课程终端的 3 秒上限、最大用时、swap 和比分

**Files:**
- Modify: `src/main.c`, `src/adapters/course_terminal.c`
- Test: `tests/test_course_terminal.py`

**Interfaces:**
- Consumes: 任务 1 的 `--draw-rule`。
- Produces: 课程模式 `--time-ms` 范围 1..2800，未显式给出时为 2500；其他模式默认仍是 1000。
- Produces: 用时输出格式 `Thinking: %.2f s | Average: %.2f s | Max: %.2f s | AI moves: %d`。
- Produces: 终端命令 `swap`，比分输出 `Match: You %d - %d AI`（双人模式为 `Match: A %d - %d B`）。

- [ ] **Step 1: 写失败的测试**，改 `tests/test_course_terminal.py`。

```python
def test_three_second_profile(self):
    for value in ("0", "2801", "3000", "15000"):
        self.assertEqual(run("quit\n", "--time-ms", value).returncode, 2, value)
    self.assertEqual(run("quit\n", "--time-ms", "2800").returncode, 0)
    default = subprocess.run([EXECUTABLE, "--mode", "course", "--help"], capture_output=True, text=True)
    self.assertIn("course default: 2500", default.stdout)
    self.assertIn("3000 ms forfeit", default.stdout)

def test_max_time_is_reported(self):
    result = run("quit\n", "--human", "white")
    self.assertRegex(result.stdout,
        r"Thinking: \d+\.\d{2} s \| Average: \d+\.\d{2} s \| Max: \d+\.\d{2} s \| AI moves: 1")

def test_swap_and_match_score(self):
    # Human (black) resigns game 1, swap, AI plays black in game 2.
    result = run("H8\nresign\nswap\nquit\n")
    self.assertEqual(result.returncode, 0, result.stderr)
    self.assertIn("Match: You 0 - 1 AI", result.stdout)
    self.assertIn("You are white.", result.stdout)
    self.assertIn("AI black: H8", result.stdout)

def test_swap_mid_game_does_not_score(self):          # Review Focus 4
    result = run("H8\nswap\nquit\n")
    self.assertIn("Match: You 0 - 0 AI", result.stdout)
    self.assertIn("You are white.", result.stdout)

def test_undo_after_game_over_retracts_score(self):
    result = run("H8\nresign\nundo\nswap\nquit\n")
    self.assertIn("Match: You 0 - 0 AI", result.stdout)
```

同时更新 `test_ai_sides_and_timing_reset` 里的两个正则以匹配新格式，把 `test_invalid_profile_options` 里的 `("--time-ms", "15000")` 保留。

- [ ] **Step 2: 运行，确认失败**

Run: `cmake --build build && ctest --test-dir build -R course_terminal --output-on-failure`
Expected: FAIL，`--time-ms 2801` 返回 0，输出里没有 `Max:` 和 `Match:`。

- [ ] **Step 3: 实现 `src/main.c`**

记录 `--time-ms` 是否显式给出。课程模式下未给出时设为 2500；范围检查改为 1..2800，错误信息 `Course mode requires --time-ms 1..2800 (margin below the 3000 ms forfeit limit).`。`usage()` 里时间那两行改为包含 `course default: 2500` 和 `3000 ms forfeit`。

- [ ] **Step 4: 实现 `src/adapters/course_terminal.c`**

- 判负线 `elapsed > 3000`，文案 `AI exceeded the 3 s limit; %s loses.`。
- 最大用时取本局保留的 AI 手中的最大值，与平均值用同一个循环计算，悔棋和重开后随之恢复。
- 比分：`banked[2]` 保存已结束并被 `swap` 或 `new` 收起的各局得分；显示时加上当前这局已结束时的结果。这样对局结束后悔棋，比分自然回退。赢一局得 1 分。下标 0 是第一局执黑的一方（人机模式下是用户）。
- `swap`：任何时候可用。当前局已结束则把它记入 `banked`，未结束则不计分。交换 `human_side`（双人模式只交换 A、B 的颜色），重开一局并清空用时统计，输出 `You are %s.` 和比分行。
- `new`：当前局已结束则记入 `banked`，然后重开，不换色。
- 每次显示棋盘后输出比分行。满盘且结果为白胜时在 `RESULT` 行前输出 `Board full: counted as a white win.`。
- 帮助文本加入 `swap`。

- [ ] **Step 5: 全量测试，确认通过**

- [ ] **Step 6: Commit**

```bash
git add -A && git commit -m "Adapt course terminal to the 3 s limit and two-game matches"
```

---

### Task 3: 窗口式棋型识别用于走法排序

**Files:**
- Modify: `include/gomoku/evaluate.h`, `src/ai/evaluate.c`, `include/gomoku/ai.h`, `src/ai/search.c`, `src/ai/position.h`, `src/ai/position.c`, `src/ai/vcf.c`, `src/main.c`, `tests/position_probe.c`, `tests/candidate_probe.c`, `tools/tactics.py`, `CMakeLists.txt`
- Create: `tests/test_ordering.c`

**Interfaces:**
- Produces（`evaluate.h`）：
  - `int evaluate_creates_four(const Board *board, Move move, Stone side);` 在空点 `move` 落下 `side` 后，是否存在一个包含该点的五格窗口，里面有四枚己方棋子和一个空点、没有对方棋子。不检查合法性和长连。
  - `int evaluate_move_order_windows(const Board *board, Move move, Stone side, const EvaluationWeights *weights);`
- Produces（`ai.h`）：`SearchLimits.use_window_ordering`（0 或 1，`ai_default_limits()` 设为 1）。
- Produces（`position.h`）：`SearchPosition.window_ordering`；`int position_move_order(const SearchPosition *position, Move move, Stone side);` 按该字段调用新旧排序函数之一。
- Produces：命令行 `--window-ordering 0|1`；`gomoku_probe` 的 `argv[13]`（现有选项占 `argv[2]` 到 `argv[12]`，`--vcf-only` 仍在最后）；`tactics.py` 把新开关依次接在 `fast_threats` 之后；`tools/tactics.py` 的 `probe_position` 读取 `case.get("window_ordering", 1)`。

窗口式分数的定义：对己方和对方两种颜色分别计算后相加，再加上原有的中心项。对一种颜色、一个方向，考察包含落点的至多五个五格窗口，跳过含对方棋子或越界的窗口，设窗口内己方棋子数（含落点）为 s：

| 情况 | 该方向得分 |
| --- | --- |
| 某窗口 s = 5 | 100000 |
| s = 4 的窗口对应两个以上不同的补点 | `open_four` |
| s = 4 的窗口只对应一个补点 | `closed_four` |
| s = 3 的窗口有两个以上 | `open_three` |
| s = 3 的窗口只有一个 | `closed_three` |
| s = 2 的窗口有两个以上 | `open_two` |
| s = 2 的窗口只有一个 | `closed_two` |

取该方向满足的最高一档。四个方向相加。

- [ ] **Step 1: 写失败的测试** `tests/test_ordering.c`（`CHECK` 宏和 `at()` 与 `tests/test_search_advanced.c` 相同），并在 `CMakeLists.txt` 注册为 `move_ordering`，链接 `gomoku_ai gomoku_rules`。

```c
static void test_jump_four(void)
{
    Board b; EvaluationWeights w = evaluation_default_weights();
    board_init(&b, 15);
    board_place(&b, at(7,3), STONE_WHITE); board_place(&b, at(7,4), STONE_WHITE);
    board_place(&b, at(7,5), STONE_WHITE); board_place(&b, at(7,2), STONE_BLACK);
    CHECK(evaluate_creates_four(&b, at(7,7), STONE_WHITE));    /* OOO.O */
    CHECK(evaluate_creates_four(&b, at(7,6), STONE_WHITE));    /* OOOO  */
    CHECK(!evaluate_creates_four(&b, at(7,8), STONE_WHITE));
    CHECK(!evaluate_creates_four(&b, at(7,7), STONE_BLACK));
    CHECK(!evaluate_creates_four(&b, at(7,4), STONE_WHITE));   /* occupied */
    CHECK(evaluate_move_order_windows(&b, at(7,7), STONE_WHITE, &w) >= w.closed_four);
    CHECK(evaluate_move_order_windows(&b, at(7,7), STONE_BLACK, &w) >= w.closed_four);  /* defender sees it */
    CHECK(evaluate_move_order(&b, at(7,7), STONE_WHITE, &w) < w.closed_four);           /* old ordering missed it */
    CHECK(evaluate_move_order_windows(&b, at(7,7), STONE_WHITE, &w) >
          evaluate_move_order_windows(&b, at(9,9), STONE_WHITE, &w));
}

static void test_open_four_and_edges(void)
{
    Board b; EvaluationWeights w = evaluation_default_weights();
    board_init(&b, 15);
    board_place(&b, at(7,5), STONE_BLACK); board_place(&b, at(7,6), STONE_BLACK); board_place(&b, at(7,7), STONE_BLACK);
    CHECK(evaluate_move_order_windows(&b, at(7,8), STONE_BLACK, &w) >= w.open_four);
    board_init(&b, 15);
    board_place(&b, at(0,0), STONE_BLACK); board_place(&b, at(0,1), STONE_BLACK); board_place(&b, at(0,2), STONE_BLACK);
    CHECK(evaluate_creates_four(&b, at(0,3), STONE_BLACK));
    CHECK(evaluate_move_order_windows(&b, at(0,3), STONE_BLACK, &w) < w.open_four);     /* edge blocks one side */
}
```

再写 `test_symmetry()`：用固定种子在 15×15 上随机放 30 子，对每个空点和两种颜色，断言 `evaluate_move_order_windows` 和 `evaluate_creates_four` 在八种旋转镜像下的值相同。

- [ ] **Step 2: 运行，确认失败**

Run: `cmake -S . -B build -G Ninja && cmake --build build`
Expected: 编译失败，两个函数未声明。

- [ ] **Step 3: 实现 `evaluate.c` 里的两个函数**，按上表。

- [ ] **Step 4: 接入开关**

- `ai.h`、`search.c`：新增字段、默认值和 `valid_limits` 检查。
- `position.c`：实现 `position_move_order()`。`ai_choose_move` 和 `ai_find_vcf` 在 `position_init` 之后设置 `position.window_ordering = limits->use_window_ordering`。
- `search.c` 的 `order_moves`、`ai_choose_move` 的兜底着法选择，以及 `vcf.c` 的攻击着法排序，都改用同一个开关（兜底着法处还没有 `SearchPosition`，直接按 `limits->use_window_ordering` 选函数）。
- `main.c`、`position_probe.c`、`candidate_probe.c`（新增可选第二个参数 0/1，缺省 1）、`tactics.py` 透传。

- [ ] **Step 5: 确认关闭开关时与 v0.5.2 一致**

Run: `python tools/benchmark.py --probe build/gomoku_probe.exe --output experiments/results/v053-ordering-off.json --repeat 1 --depth 5`，运行前临时让 `benchmark.py` 传 `window_ordering = 0`（给它加 `--window-ordering` 参数，缺省 1），再与 `baselines/v0.5.2` 的探针在相同参数下的 `score` 和落点逐题比较。
Expected: 全部相同。v0.5.2 的探针从 `baselines/v0.5.2/source.zip` 解压到临时目录后单独构建。

- [ ] **Step 6: 全量测试，确认通过**

- [ ] **Step 7: Commit**

```bash
git add -A && git commit -m "Order moves with window-based shapes that see broken fours"
```

---

### Task 4: 成四着法不参与候选截断

**Files:**
- Modify: `include/gomoku/ai.h`, `src/ai/search.c`, `src/main.c`, `tests/position_probe.c`, `tools/tactics.py`, `CMakeLists.txt`
- Create: `tests/test_diagnostics.py`
- Test: `tests/test_search_advanced.c`

**Interfaces:**
- Consumes: 任务 3 的 `evaluate_creates_four()`。
- Produces: `SearchLimits.keep_fours`（0 或 1，默认 1）；`SearchResult.kept_fours`（`uint64_t`，被免截断保留下来的着法累计数）；命令行 `--keep-fours 0|1`；探针 `argv[14]` 和 JSON 字段 `"kept_fours"`；`tactics.py` 读取 `case.get("keep_fours", 1)`。

规则：`order_moves` 截断时，前 `max_candidates` 个照旧保留；排在其后的着法里，`evaluate_creates_four(board, move, side)` 为真的也保留，接在后面。保留集合在历史启发排序之前确定。着法在 `generate_moves` 里已经过 `rules_is_legal`，所以黑棋的禁手点不会进来。局面里已有己方或对方的一步胜点时，现有代码本来就不截断，不用改。

- [ ] **Step 1: 写失败的 C 测试**，加到 `tests/test_search_advanced.c`。

```c
static void test_fours_survive_truncation(void)
{
    /* White threatens OOO.O at (7,7) far down the ordering; black must not
     * evaluate the position as quiet when the candidate cut is 1. */
    Board b; SearchLimits limits = ai_default_limits(); SearchResult on, off;
    board_init(&b, 15);
    /* fixture: copy the stones of case 0 in data/diagnostics/yixin-v052.json after bad_move (6,11),
     * white to move. */
    load_diagnostic_after_bad_move(&b);
    limits.max_depth = 2; limits.max_candidates = 4; limits.vcf_depth = 0; limits.verify_wins = 0;
    limits.keep_fours = 1;
    CHECK(ai_choose_move(&b, STONE_WHITE, rules_freestyle(), &limits, NULL, &on) == AI_OK);
    limits.keep_fours = 0;
    CHECK(ai_choose_move(&b, STONE_WHITE, rules_freestyle(), &limits, NULL, &off) == AI_OK);
    CHECK(on.kept_fours > 0);
    CHECK(off.kept_fours == 0);
}
```

`load_diagnostic_after_bad_move()` 把那个案例的 `black`、`white` 坐标和 `bad_move` 以常量数组写在测试文件里。`verify_wins` 字段由任务 5 加入；本任务先不写这一行，任务 5 再补上。

- [ ] **Step 2: 写失败的验收测试** `tests/test_diagnostics.py`，在 `CMakeLists.txt` 注册为 `yixin_diagnostics`（参数为 `$<TARGET_FILE:gomoku_probe>`，超时 120 秒）。

```python
"""Acceptance for the two Yixin losses saved in data/diagnostics/yixin-v052.json."""
import json, sys, unittest
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from tactics import probe_position
PROBE = Path(sys.argv.pop(1)).resolve()
FREESTYLE, COURSE = json.loads((ROOT / "data/diagnostics/yixin-v052.json").read_text(encoding="utf-8"))["cases"]
MATE = 5_000_000

def probe(case, vcf_depth, **switches):
    # depth tt ordering incremental vcf_depth vcf_nodes nodes time_ms
    return probe_position(PROBE, {**case, **switches}, [12, 4, 1, 1, vcf_depth, 1000, 0, 1000])

class Diagnostics(unittest.TestCase):
    def test_switches_off_reproduce_v052(self):
        off = dict(window_ordering=0, keep_fours=0, verify_wins=0)
        result = probe(FREESTYLE, 8, **off)
        self.assertEqual([result["row"], result["col"]], FREESTYLE["bad_move"])
        self.assertGreater(result["score"], MATE)
        self.assertGreater(probe(COURSE, 0, **off)["score"], MATE)

    def test_candidate_fix_alone(self):
        only = dict(window_ordering=1, keep_fours=1, verify_wins=0)
        result = probe(FREESTYLE, 8, **only)
        self.assertNotEqual([result["row"], result["col"]], FREESTYLE["bad_move"])
        self.assertLess(result["score"], MATE)
        self.assertLess(probe(COURSE, 0, **only)["score"], MATE)

if __name__ == "__main__":
    unittest.main()
```

`test_candidate_fix_alone` 是规格 5.1 的验收。如果实现后它不通过，按 superpowers:systematic-debugging 查清被截掉的是哪一手，不要放宽断言。

- [ ] **Step 3: 运行，确认失败**

Run: `cmake -S . -B build -G Ninja && cmake --build build`
Expected: 编译失败，`keep_fours` 和 `kept_fours` 不存在。

- [ ] **Step 4: 实现**：字段、默认值、`valid_limits`、`order_moves` 的保留规则、统计、命令行和探针透传。

- [ ] **Step 5: 全量测试，确认通过**

`test_switches_off_reproduce_v052` 里的 `verify_wins=0` 此时还没有对应开关，`tactics.py` 先忽略未知键；任务 5 接上后这条测试才真正约束第三个开关。

- [ ] **Step 6: 测量开销**

Run: `python tools/benchmark.py --probe build/gomoku_probe.exe --output experiments/results/v053-keep-fours.json --repeat 3 --depth 5`
记录各题中位耗时与任务 3 结束时的对比，写进提交说明。耗时增加超过一倍时，在本任务内把成四判断限制在窗口排序分数达到 `closed_four` 的着法上再测。

- [ ] **Step 7: Commit**

```bash
git add -A && git commit -m "Keep four-making moves outside the candidate cut"
```

---

### Task 5: 必胜级分数复核

**Files:**
- Modify: `include/gomoku/ai.h`, `src/ai/search.c`, `src/ai/transposition.c`, `src/ai/transposition.h`, `src/adapters/common.c`, `src/main.c`, `tests/position_probe.c`, `tools/tactics.py`
- Test: `tests/test_search_advanced.c`, `tests/test_diagnostics.py`

**Interfaces:**
- Produces: `SearchLimits.verify_wins`（0 或 1，默认 1，与 `vcf_depth` 无关）；`SearchResult.verify_rejections`（`int`）；命令行 `--verify-wins 0|1`；探针 `argv[15]` 和 JSON 字段 `"verify_rejections"`；`tactics.py` 读取 `case.get("verify_wins", 1)`；统计行追加 `verify_rejections=%d`。
- Produces: `void tt_clear(TranspositionTable *table);`

行为（仅 `verify_wins == 1` 时）：

1. 迭代加深中某一层返回的分数大于 `AI_MATE_SCORE / 2` 时，在 `search.position` 上走出拟选着法。该手直接获胜则接受。否则对对手运行 `vcf_search`：深度 8，节点上限 20000，时间上限为剩余预算的四分之一，共用 `search.budget`。然后撤销该手。
2. 对手 VCF 为 `VCF_WIN`：这一手被否决。记下它和它的已证明负分 `-(AI_MATE_SCORE - proof.length - 1)`，`++verify_rejections`，把它加入根节点排除表，`tt_clear()`，把 `result->move` 改为未被排除的合法着法里排序分最高的一个、`completed_depth` 置 0，然后从深度 1 重新迭代。
3. 其他结果（未找到、未知、不支持）：接受该手，以 `AI_STOP_TACTIC` 停止，和现在一样。
4. 否决次数达到 4，或根节点没有未被排除的着法：返回被否决着法里对手 VCF 最长的一手，分数为它的已证明负分，`stop` 为 `AI_STOP_TACTIC`。
5. 分数小于 `-AI_MATE_SCORE / 2` 时不再提前停止，继续加深到 `max_depth` 或预算用完。
6. 开局处由己方 VCF 证明的胜（`AI_STOP_VCF`）不复核。
7. 根节点排除表只在 `ply == 0` 的着法生成里生效，容量 4。

- [ ] **Step 1: 写失败的测试**，加到 `tests/test_diagnostics.py`。

```python
    def test_verification_alone_rejects_the_bad_move(self):
        only = dict(window_ordering=0, keep_fours=0, verify_wins=1)
        result = probe(FREESTYLE, 8, **only)
        self.assertNotEqual([result["row"], result["col"]], FREESTYLE["bad_move"])
        self.assertLess(result["score"], MATE)
        self.assertGreaterEqual(result["verify_rejections"], 1)
        course = probe(COURSE, 0, **only)
        self.assertLess(course["score"], MATE)          # every reply loses; no positive mate may be reported

    def test_defaults_meet_the_spec(self):
        result = probe(FREESTYLE, 8)
        self.assertNotEqual([result["row"], result["col"]], FREESTYLE["bad_move"])
        self.assertLess(result["score"], MATE)
        self.assertLess(probe(COURSE, 0)["score"], MATE)

    def test_budget_is_respected(self):                  # Review Focus 1
        for case, vcf in ((FREESTYLE, 8), (COURSE, 0)):
            result = probe_position(PROBE, case, [12, 4, 1, 1, vcf, 1000, 0, 300])
            self.assertLessEqual(result["elapsed_ms"], 400)
```

加到 `tests/test_search_advanced.c`：

```c
static void test_verification_edge_cases(void)       /* Review Focus 2 */
{
    Board b; SearchLimits limits = ai_default_limits(); SearchResult r; Move only = at(7,4);
    /* Black has a four with one completion point: the search must return that block. */
    board_init(&b, 15);
    board_place(&b, at(7,0), STONE_BLACK); board_place(&b, at(7,1), STONE_BLACK);
    board_place(&b, at(7,2), STONE_BLACK); board_place(&b, at(7,3), STONE_BLACK);
    board_place(&b, at(9,0), STONE_WHITE); board_place(&b, at(9,2), STONE_WHITE);
    board_place(&b, at(11,4), STONE_WHITE); board_place(&b, at(11,6), STONE_WHITE);
    limits.max_depth = 4;
    CHECK(ai_choose_move(&b, STONE_WHITE, rules_freestyle(), &limits, NULL, &r) == AI_OK);
    CHECK(move_equal(r.move, only));                   /* the forced block is still returned */
    CHECK(rules_is_legal(rules_freestyle(), &b, r.move, STONE_WHITE));
    CHECK(r.score < AI_MATE_SCORE / 2);
}
```

再加一条：把 `FREESTYLE` 案例的局面写成常量（复用任务 4 的夹具，去掉 `bad_move`，黑方行棋），`max_candidates = 1`、`verify_wins = 1`，断言返回的着法合法且 `verify_rejections <= 4`。并补上任务 4 测试里的 `limits.verify_wins = 0`。

- [ ] **Step 2: 运行，确认失败**

Run: `cmake --build build`
Expected: 编译失败，`verify_wins` 不存在。

- [ ] **Step 3: 实现** `tt_clear`、新字段、根节点排除、上面七条行为、统计输出和各处透传。

- [ ] **Step 4: 全量测试，确认通过**

- [ ] **Step 5: Commit**

```bash
git add -A && git commit -m "Verify winning scores against the opponent's VCF before trusting them"
```

---

### Task 6: 测速模式

**Files:**
- Create: `src/adapters/bench.c`
- Modify: `include/gomoku/adapters.h`, `src/main.c`, `CMakeLists.txt`
- Test: `tests/test_protocol.py`

**Interfaces:**
- Produces: `int bench_run(const RuleSet *rules, const SearchLimits *limits, FILE *output);`
- Produces: `gomoku --mode bench [--rules ...] [--depth N]`，输出每个局面一行 `BENCH position=%d depth=%d nodes=%llu ms=%llu`，最后一行 `BENCH total nodes=%llu ms=%llu nps=%llu`。

在 bench 模式下 `main.c` 把 `time_limit_ms` 和 `node_limit` 置 0、未显式给出深度时用 8、规则默认 course2025。局面是源码里固定的三个着法序列（开局 6 手、中盘约 20 手、任务 4 夹具的局面），逐手用 `game_play` 摆出，保证合法。本计划只测 `classic` 评估；网络评估的测速在 v0.6 的计划里沿用这个模式。

- [ ] **Step 1: 写失败的测试**，加到 `tests/test_protocol.py`。

```python
def test_bench_is_deterministic(self):
    runs = [subprocess.run([EXECUTABLE, "--mode", "bench", "--depth", "4"], capture_output=True, text=True, timeout=60)
            for _ in range(2)]
    for run_ in runs:
        self.assertEqual(run_.returncode, 0, run_.stderr)
    lines = [r.stdout.splitlines() for r in runs]
    self.assertEqual(len(lines[0]), 4)
    self.assertRegex(lines[0][-1], r"^BENCH total nodes=\d+ ms=\d+ nps=\d+$")
    nodes = [[re.search(r"nodes=(\d+)", line).group(1) for line in run_] for run_ in lines]
    self.assertEqual(nodes[0], nodes[1])
```

- [ ] **Step 2: 运行，确认失败**（`--mode bench` 被当作非法值，返回 2）

- [ ] **Step 3: 实现**

- [ ] **Step 4: 全量测试，确认通过**

- [ ] **Step 5: Commit**

```bash
git add -A && git commit -m "Add a fixed-position bench mode for cross-machine speed ratios"
```

---

### Task 7: arena 并行对局

**Files:**
- Modify: `tools/arena.py`
- Test: `tests/test_tools.py`

**Interfaces:**
- Produces: `python tools/arena.py --config C --output D --jobs N`，N 取 1 到 4，缺省 1。`run_match(config, output, jobs=1)`。

各局用线程池并行（每局的工作量都在引擎子进程里）。`games.jsonl`、`moves.csv` 和日志的内容与顺序仍按 `game_id` 排列，与 `--jobs 1` 的格式相同。任何一局写完后立即落盘。

- [ ] **Step 1: 写失败的测试**

```python
def test_parallel_jobs_keep_order_and_counts(self):
    serial = run_fake_match(jobs=1)      # existing fake-engine helper, extended with a jobs argument
    parallel = run_fake_match(jobs=3)
    self.assertEqual([r["game_id"] for r in parallel.records], [r["game_id"] for r in serial.records])
    self.assertEqual(parallel.summary["games"], serial.summary["games"])
    self.assertEqual(parallel.summary["termination_counts"], serial.summary["termination_counts"])

def test_jobs_range(self):
    for bad in ("0", "5"):
        self.assertEqual(run_arena_cli("--jobs", bad).returncode, 2)
```

`run_fake_match` 和 `run_arena_cli` 是对文件里现有假引擎对局代码的封装。

- [ ] **Step 2: 运行，确认失败**

- [ ] **Step 3: 实现**

- [ ] **Step 4: 全量测试，确认通过**

- [ ] **Step 5: Commit**

```bash
git add -A && git commit -m "Run arena games in parallel with stable record order"
```

---

### Task 8: 验收对局、默认值决定、冻结

**Files:**
- Create: `data/openings/course-confirm-v053.json`, `data/openings/yixin-confirm-course-v053.json`
- Create: `experiments/configs/course-v053-v052-vcf0.json`, `experiments/configs/course-v053-v052-vcf8.json`, `experiments/configs/yixin-course-v053.json`
- Create: `docs/VALIDATION_V053.md`
- Modify: `src/main.c`, `src/adapters/*.c`, `CMakeLists.txt`, `tests/test_protocol.py`（版本号）, `README.md`, `docs/PROJECT_PLAN.md`

**Interfaces:**
- Consumes: 任务 1 的 `draw_white_wins`，任务 7 的 `--jobs`，任务 6 的 `--mode bench`。
- Produces: `baselines/v0.5.3/`，后续计划以它为对手和第 0 代数据来源。

- [ ] **Step 1: 生成此前没有用过的开局**

```bash
python tools/generate_openings.py --count 100 --seed 61209 --rules course2025 --split heldout \
  --exclude data/openings/course-dev.json --exclude data/openings/course-confirm-v052.json \
  --exclude data/openings/yixin-dev-course.json --output data/openings/course-confirm-v053.json
python tools/generate_openings.py --count 8 --seed 61210 --rules course2025 --split heldout \
  --exclude data/openings/course-dev.json --exclude data/openings/course-confirm-v052.json \
  --exclude data/openings/yixin-dev-course.json --exclude data/openings/course-confirm-v053.json \
  --output data/openings/yixin-confirm-course-v053.json
```

- [ ] **Step 2: 写对局配置并提交**（在看到任何结果之前）

三个配置都是 `"rules": "course2025"`、`"time_ms": 1000`、`"hard_timeout_ms": 2000`、`"depth": 12`、`"draw_white_wins": true`、`"rules_options": {"center_first": true, "white_opening": "any"}`。

| 配置 | 引擎 a | 引擎 b | 开局 | pairs |
| --- | --- | --- | --- | --- |
| `course-v053-v052-vcf0.json` | `build/gomoku.exe --vcf-depth 0` | `baselines/v0.5.2/gomoku.exe` | `course-confirm-v053.json` | 100 |
| `course-v053-v052-vcf8.json` | `build/gomoku.exe --vcf-depth 8` | `baselines/v0.5.2/gomoku.exe` | 同上 | 100 |
| `yixin-course-v053.json` | 由 Step 4 决定的默认配置 | 弈心，参数照抄 `yixin-course-1000.json` | `yixin-confirm-course-v053.json` | 8 |

```bash
git add -A && git commit -m "Fix v0.5.3 acceptance openings and match configs before running"
```

- [ ] **Step 3: 跑两组对 v0.5.2 的比赛**（各约 45 分钟，先后跑，不同时跑）

```bash
python tools/arena.py --config experiments/configs/course-v053-v052-vcf0.json --output experiments/results/course-v053-v052-vcf0 --jobs 4
python tools/arena.py --config experiments/configs/course-v053-v052-vcf8.json --output experiments/results/course-v053-v052-vcf8 --jobs 4
```

Expected: 两组的 `termination_counts` 都只有 `normal`。出现超时、非法着法或崩溃时先查原因并修复，修复后两组都重跑。

- [ ] **Step 4: 按规格决定默认值和是否通过**

- 进攻 VCF：`vcf8` 组的 `normal_a_score_rate` 高于 `vcf0` 组，且 `vcf8` 的 95% 区间下界高于 `vcf0` 的得分率时，课程规则默认改为 `--vcf-depth 8`（删掉 `main.c` 里把它置 0 的那一行，并更新 `test_course_vcf_is_opt_in`）。否则保持关闭。
- 通过条件：被选为默认的那一组，`normal_a_score_95_cluster_ci` 的下界大于 0.5。
- 不通过时不冻结。把结果和各开关的对照写进 `docs/VALIDATION_V053.md`，停下来向用户报告。规格规定最多延到 12 月 11 日，届时仍不通过则冻结"v0.5.2 的搜索（三个开关默认 0）加任务 1、2 的规则适配"。

- [ ] **Step 5: 对弈心重赛 16 局**（记录结果，不设通过线）

```bash
python tools/arena.py --config experiments/configs/yixin-course-v053.json --output experiments/results/yixin-course-v053 --jobs 2
```

- [ ] **Step 6: 版本号改为 0.5.3**

`grep -rn "0\.5\.2" src CMakeLists.txt tests/test_protocol.py` 列出的每一处。全量测试通过。

- [ ] **Step 7: 写 `docs/VALIDATION_V053.md`**

内容：三组比赛的配置、胜负、得分率、区间、用时分布；两个诊断局面在各开关组合下的落点和分数；任务 4 的开销测量；`--mode bench --depth 8` 在 9700X 上的输出；默认值决定及依据；已知限制。同时更新 `README.md` 的选项说明和 `docs/PROJECT_PLAN.md` 末尾的状态段落。

- [ ] **Step 8: 冻结并推送**

```bash
python tools/snapshot.py --name v0.5.3 --executable build/gomoku.exe
git add -A && git commit -m "Freeze v0.5.3" && git push
```

- [ ] **Step 9: 请用户在笔记本上测速**

把 `baselines/v0.5.3/gomoku.exe` 拷到笔记本，运行 `gomoku.exe --mode bench --depth 8`，把输出发回。用两台机器的 `nps` 之比修正规格第 7 节的时间换算，并把比值写进 `docs/VALIDATION_V053.md` 和规格第 9 节。
