# v0.6 网络评估与第 0 代权重 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** C 引擎可以用 `--eval nn` 以一个线型棋型网络做估值和走法排序，并得到一套用 Rapfi 标注数据训练出的第 0 代权重，测出它对 v0.5.3 的强弱。

**Architecture:** 每个点在四个方向各取 9 格线段，线段映射成一个棋型编号，编号查表得到 32 维整数向量。全盘向量之和经过两层小全连接得到估值，每个点四个方向的标量查表之和是走法分数。落子只改动 36 个（点，方向）的编号，所以累加器增量更新。Python 端有一份只用 numpy 的整数参考实现，C 的结果必须与它逐位相等；PyTorch 浮点模型训练后量化导出为生成的 C 源文件。

**Tech Stack:** C99（引擎，无新依赖）；Python 3.13 + numpy（测试、数据处理，系统解释器）；PyTorch CUDA 版（只在 `training/.venv` 里，只用于训练）；Rapfi 0.43.01（`enemy/rapfi`，只用于生成和标注数据）。

**Spec:** `docs/superpowers/specs/2026-12-05-nn-eval-rl-design.md` 第 5.3、5.4 节（含 12-06 修订）。循环训练（多代、对手池）和第 7 节的定版比赛不在本计划内。

## Global Constraints

- 参赛程序是 C99，运行时不依赖 Python、GPU、网络、第三方库，不读外部权重文件。必须保留不依赖 AVX2 的构建。
- 推理全部用整数运算，纯 C 循环，不写汇编。
- `--eval classic` 是默认值，行为与 v0.5.3.1 完全相同（固定深度结果逐项相同）。
- 一步胜点、禁手、VCF、成四着法不截断都留在规则层和搜索层，网络不参与。
- 估值限制在 ±1,000,000 内。
- Rapfi 的代码和权重不进仓库、不进参赛程序。网络结构、推理、训练代码自己写。
- 课程报告不贴代码，代码会查重。
- 计时评测进行时不跑自对弈和训练；并行计时对局不超过 4。
- 每个文件保持原有的行尾（仓库里 CRLF 和 LF 混用）。新文件用 LF。
- 现有 17 组 CTest 始终通过。
- 提交信息末尾带 `Co-Authored-By: Claude Fable 5.2 <noreply@anthropic.com>`。

## 整数推理的定义（所有任务共用）

这是 C 实现、numpy 参考实现、导出脚本共同遵守的唯一定义。

**棋型编号。** 格子状态：0 空，1 黑，2 白，3 棋盘外。方向 d 的步进 (dr, dc)：d=0 (0,1)，d=1 (1,0)，d=2 (1,1)，d=3 (1,−1)。点 p 在方向 d 的线段是 p−4·步进 到 p+4·步进 共 9 格，原始编号 `raw = Σ s_i · 4^i`，i=0 是 p−4·步进 那一格。`rev(raw)` 是把 9 格倒序后的编号，`canon = min(raw, rev(raw))`。合法线段：中心格不是 3；中心左侧一旦出现非 3 的格子，它右边直到中心都不是 3；右侧对称。把所有合法线段的 `canon` 去重后升序排列，名次就是紧凑编号 `id`，总数记为 `NN_PATTERNS`（由任务 1 算出并写进生成的头文件）。

**参数。** `NN_DIM = 32`。`F[NN_PATTERNS][32]` int16；`P[2][NN_PATTERNS]` int16；对 s ∈ {0 黑方行棋, 1 白方行棋}：`W1[s][32][32]`、`W2[s][32][32]`、`W3[s][32]` int8，`B1[s][32]`、`B2[s][32]`、`B3[s]` int32。

**估值。**

```
acc[k] = Σ_{p ∈ 全部棋盘点, d ∈ 0..3} F[id(p,d)][k]            (int32)
x0[k]  = acc[k] <= 0 ? 0 : min(acc[k] / 256, 127)
x1[j]  = clamp_0_127((B1[s][j] + Σ_k W1[s][j][k]·x0[k]) 向下取整除以 64)
x2[j]  = clamp_0_127((B2[s][j] + Σ_k W2[s][j][k]·x1[k]) 向下取整除以 64)
out    = B3[s] + Σ_k W3[s][k]·x2[k]                              (int32)
score  = clamp(out 向零取整除以 8, −1000000, 1000000)
```

“向下取整除以 64”在结果为负时反正被截到 0，所以 C 里先判 `<= 0` 再做正数除法。`out / 8128` 是“行棋方胜率”的 logit。

**走法分数。** `policy(p, s) = Σ_{d} P[s][id(p,d)]`，p 是空点。

**与浮点模型的对应。** `F = round(φ·32768)`，`W = round(w·64)`，`B1,B2 = round(b·8128)`，`B3 = round(b·8128)`，`P = round(π·32)`，都截断到各自类型的范围。浮点模型里 `h0 = clip(Σφ·128/127, 0, 1)`，`h1 = clip(w1·h0 + b1, 0, 1)`，`h2` 同理，`logit = w3·h2 + b3`，`π_s(棋型) = u_s · φ(棋型)`。

## File Structure

| 文件 | 职责 |
| --- | --- |
| `training/patterns.py` | 棋型编号：合法线段枚举、`canon`、紧凑编号表、从棋盘取编号 |
| `training/intref.py` | numpy 整数参考推理，读 `.npz` 权重 |
| `training/export.py` | 把整数权重写成 `.npz` 和 `src/ai/nn_weights.c`、`src/ai/nn_weights.h`；可生成固定种子的随机权重 |
| `training/weights/*.npz` | 各代整数权重（提交） |
| `src/ai/nn.h`、`src/ai/nn.c` | C 推理：编号、累加器、增量更新、估值、走法分数 |
| `src/ai/nn_weights.h`、`src/ai/nn_weights.c` | 生成文件，只有常量数组 |
| `tests/test_nn.c`、`tests/nn_probe.c`、`tests/test_nn_python.py`、`tests/test_nn_parity.py` | 测试 |
| `training/openings.py` | 生成给 Rapfi 的起始局面 |
| `training/rapfi_selfplay.py` | 多进程驱动 Rapfi `selfplay`，分片输出 |
| `training/dataset.py` | 解析 Rapfi 的 txt 数据，按课程规则复核，去重，按整局划分，写 `.npz` |
| `training/model.py`、`training/train.py` | 浮点模型、量化、训练 |
| `docs/VALIDATION_V06.md` | 数据量、训练曲线摘要、速度、对战结果 |

`training/.venv/`、`training/data/`、`training/runs/` 加入 `.gitignore`。

## Review Focus

1. **非 15 路棋盘和棋盘边缘。** `--eval nn --size 9` 或 19 不崩溃，边缘点的线段用“棋盘外”状态。测试在任务 2。
2. **极端局面的数值范围。** 接近满盘时累加器和各层中间值不溢出，估值在 ±1,000,000 内，不会被当成胜负分数。测试在任务 2。
3. **网络给禁手点或被占点高分。** 黑方禁手点走法分数再高也不会被下出；合法性仍先于排序。测试在任务 3。
4. **Rapfi 数据文件被截断或有坏行。** 进程被杀后最后一行不完整，解析器跳过并计数，不崩溃，也不把半行当数据。测试在任务 4。
5. **生成的权重与代码不匹配。** 换了棋型定义却没重新导出时，编译期或启动自检失败，而不是悄悄读错行。测试在任务 2。

---

### Task 1: 棋型编号、整数参考实现、权重导出

**Files:**
- Create: `training/patterns.py`, `training/intref.py`, `training/export.py`, `training/__init__.py`（空）, `training/weights/random-1.npz`, `src/ai/nn_weights.h`, `src/ai/nn_weights.c`
- Test: `tests/test_nn_python.py`
- Modify: `CMakeLists.txt`（注册 `nn_python`）, `.gitignore`

**Interfaces:**
- Produces:
  - `patterns.raw_index(cells: Sequence[int]) -> int`、`patterns.reverse(raw) -> int`、`patterns.is_valid(raw) -> bool`
  - `patterns.CANON: np.ndarray`（升序的合法 canon 值）、`patterns.COUNT: int`、`patterns.RAW_TO_ID: np.ndarray[int32]`（长度 4^9，非法为 −1）
  - `patterns.board_ids(board: np.ndarray[size,size] 取值 0/1/2) -> np.ndarray[size,size,4] int32`
  - `intref.load(path) -> dict`（键 `F,P,W1,B1,W2,B2,W3,B3`，形状如上节）
  - `intref.evaluate(weights, board, side) -> (score: int, out: int)`，`side` 为 1 黑、2 白
  - `intref.policy(weights, board, side) -> np.ndarray[size,size] int32`（被占点为 0）
  - `export.random_weights(seed: int) -> dict`、`export.write_npz(weights, path)`、`export.write_c(weights, header_path, source_path)`
  - `nn_weights.h` 定义 `NN_DIM`、`NN_PATTERNS`，声明 `nn_F`、`nn_P`、`nn_W1`、`nn_B1`、`nn_W2`、`nn_B2`、`nn_W3`、`nn_B3`（`const`，类型如上节）和 `nn_canon[NN_PATTERNS]`（`const int32_t`，升序 canon 值，供 C 端自检）

- [ ] **Step 1: 写失败的测试** `tests/test_nn_python.py`（unittest，只依赖 numpy）：
  - `raw_index([0]*9) == 0`；`raw_index([1]+[0]*8) == 1`；`raw_index([0]*8+[2]) == 2 * 4**8`。
  - `reverse(reverse(r)) == r` 对 1000 个随机 r 成立。
  - `is_valid`：中心为 3 非法；`[3,3,0,0,0,0,0,0,0]` 合法；`[3,0,3,0,0,0,0,0,0]` 非法；`[0,3,0,0,0,0,0,0,0]` 非法。
  - `COUNT == len(set(CANON))`，`CANON` 严格升序，`RAW_TO_ID[r] == RAW_TO_ID[reverse(r)]` 对所有合法 r 成立。
  - 15 路空棋盘上 `board_ids` 没有 −1；角点 (0,0) 方向 0 的线段是 `[3,3,3,3,0,0,0,0,0]`。
  - 把棋盘转置后，方向 0 和方向 1 的编号互换（`ids[r,c,0] == ids_T[c,r,1]`）。
  - `intref.evaluate` 对同一输入两次结果相同；`abs(score) <= 1000000`；满盘随机棋盘上不抛异常。
  - `write_npz` 后 `load` 得到的数组与原来逐项相等。
- [ ] **Step 2:** 运行 `python tests/test_nn_python.py`，预期因模块不存在而失败。
- [ ] **Step 3:** 实现三个模块。`random_weights(seed)` 用 `np.random.default_rng(seed)`：F 取 [−600, 600]，P 取 [−300, 300]，W 取 [−40, 40]，B1/B2 取 [−2000, 2000]，B3 取 [−500, 500]，并强制 `F[id] `对 canon 相同的行共用（按紧凑编号存储自然满足）。`write_c` 每行最多 16 个数。
- [ ] **Step 4:** `python -m training.export --random 1 --npz training/weights/random-1.npz --c src/ai/nn_weights` 生成文件；运行测试，预期通过。`NN_PATTERNS` 实际为 22143（`F` 表 1.4 MB）。
- [ ] **Step 5:** 注册 CTest `nn_python`，`.gitignore` 加三项，提交。

### Task 2: C 推理与逐位一致性

**Files:**
- Create: `src/ai/nn.h`, `src/ai/nn.c`, `tests/test_nn.c`, `tests/nn_probe.c`, `tests/test_nn_parity.py`
- Modify: `CMakeLists.txt`（`gomoku_ai` 加 `nn.c`、`nn_weights.c`；目标 `gomoku_nn_tests`、`gomoku_nn_probe`；CTest `nn_inference`、`nn_parity`）

**Interfaces:**
- Consumes: `nn_weights.h` 的数组；`training.intref`。
- Produces（`src/ai/nn.h`）:

```c
typedef struct {
    int32_t acc[NN_DIM];
    int32_t raw[GOMOKU_MAX_CELLS][4];   /* 原始编号，按 row * GOMOKU_MAX_SIZE + col 存 */
} NnState;

int  nn_self_check(void);                                  /* 1 = 枚举出的 canon 表与 nn_canon 相同 */
void nn_init(NnState *state, const Board *board);          /* 从头计算 */
void nn_update(NnState *state, const Board *board, Move move); /* board 已经落子或已经提子之后调用 */
int  nn_evaluate(const NnState *state, Stone side);        /* 行棋方视角，已截断到 ±1000000 */
int  nn_output(const NnState *state, Stone side);          /* 缩放前的 out，供测试用 */
int  nn_policy(const NnState *state, Move move, Stone side);
```

  `nn_update` 对落子和提子用同一条路径：对四个方向上 move−4 到 move+4 的每个在盘内的点，按当前棋盘重算该方向的编号，累加器减旧加新。紧凑编号表在第一次调用时建立（4^9 项的 `int32_t` 静态数组）。
- `gomoku_nn_probe`：标准输入每行一个局面，`size 黑方或白方行棋(1|2) 着法数 r c r c …`（按落子顺序，黑先），每行输出 `score out` 后跟 `size*size` 个走法分数（被占点输出 0）。

- [ ] **Step 1: 写失败的测试** `tests/test_nn.c`：
  - `nn_self_check() == 1`。
  - 固定种子随机对局 200 局（15 路，每局随机落到满盘或 120 手）：每手后 `nn_update` 得到的 `acc` 和全部 `id` 与新 `nn_init` 的结果 `memcmp` 相等。
  - 落 30 手后按相反顺序提子并 `nn_update`，回到与空棋盘 `nn_init` 相同的状态。
  - 9 路和 19 路棋盘各跑 20 局同样的检查（Review Focus 1）。
  - 满盘、全黑、全白三种棋盘上 `nn_evaluate` 的绝对值不超过 1000000（Review Focus 2）。
- [ ] **Step 2:** 构建并运行，预期链接失败。
- [ ] **Step 3:** 实现 `nn.c`。`nn_self_check` 重新枚举合法线段并与 `nn_canon` 比较，这是 Review Focus 5 的保证；另在 `nn.c` 里用数组大小做编译期断言 `sizeof(nn_canon) / sizeof(nn_canon[0]) == NN_PATTERNS`。
- [ ] **Step 4:** 运行 `gomoku_nn_tests`，预期通过。
- [ ] **Step 5: 写一致性测试** `tests/test_nn_parity.py`：固定种子生成 300 个随机局面（15 路 260 个，9 路和 19 路各 20 个，着法数 0 到满盘均匀），喂给 `gomoku_nn_probe`，与 `intref.evaluate`、`intref.policy`（读 `training/weights/random-1.npz`）比较，`score`、`out`、每个走法分数都必须相等。参数：probe 路径、npz 路径。
- [ ] **Step 6:** 实现 `nn_probe.c`，运行，预期通过。
- [ ] **Step 7:** 全量 `ctest`（应为 20 组），提交。

### Task 3: 接入搜索

**Files:**
- Modify: `include/gomoku/ai.h`（`SearchLimits.use_nn`）, `src/ai/position.h`, `src/ai/position.c`, `src/ai/search.c`（`valid_limits`、`position_init` 调用处）, `src/main.c`（`--eval classic|nn`、帮助文本）, `src/adapters/bench.c`（无需改接口，`limits` 已传入）, `tests/position_probe.c`（argv[16] `use_nn`，JSON 字段 `eval`）, `tools/tactics.py`（`case.get("use_nn", 0)`）, `tools/arena.py`（引擎配置里已有的额外命令行参数机制，确认 `--eval nn` 能传入；不能则加）
- Test: `tests/test_search_advanced.c`, `tests/test_protocol.py`, `tests/test_core.c`

**Interfaces:**
- Consumes: 任务 2 的 `nn.h`。
- Produces: `SearchLimits.use_nn`（0/1，默认 0）；`SearchPosition` 增加 `int use_nn; NnState nn;`；`position_init` 之后由调用者设置 `use_nn` 并调用新函数 `void position_enable_nn(SearchPosition *position);`（内部 `nn_init`）；`position_make`/`position_unmake` 在 `use_nn` 时调用 `nn_update`；`position_evaluate` 在 `use_nn` 时返回 `nn_evaluate`；`position_move_order` 在 `use_nn` 时返回 `nn_policy`。`use_nn` 时跳过 `evaluate_line` 的增量更新（胜点缓存照常）。命令行 `--eval classic|nn`。

- [ ] **Step 1: 写失败的测试**
  - `test_search_advanced.c`：`use_nn = 1`、深度 4、15 路课程规则，从 5 个固定局面搜索，返回着法合法；黑方有禁手点的局面（复用 `tests/test_course_rules.c` 里的三三局面）里，把 `nn_policy` 最高的点恰为禁手点的情形搜一次，返回着法不是禁手点（Review Focus 3；局面在测试里搜索构造：枚举黑方禁手点，断言结果不在其中）。
  - 同一文件：`use_nn = 1` 时己方一步成五的局面返回胜着且分数为必胜级；对方一步成五的局面返回挡点。
  - `test_search_advanced.c`：`use_nn = 0` 的结果与改动前相同，用现有固定深度断言即可，不新增。
  - `test_protocol.py`：`--eval nn --mode bench --depth 4` 正常输出 `BENCH total`；`--eval bogus` 退出码非 0；`--eval nn --size 9 --mode selfplay --depth 2` 正常结束。
- [ ] **Step 2:** 运行，预期失败（字段不存在）。
- [ ] **Step 3:** 实现。`ai_choose_move` 里搜索前的保底着法仍用手工排序。
- [ ] **Step 4:** 运行全量 `ctest`，预期通过。运行 `.superpowers/compare_v052.py 0 0 0`，确认三个开关全关且 `use_nn = 0` 时 54 次固定深度搜索仍与 v0.5.2 相同。
- [ ] **Step 5:** 记录速度：`build/gomoku.exe --mode bench --depth 8` 与加 `--eval nn` 各跑三次取中位数，写进 `docs/VALIDATION_V06.md`。随机权重下节点数没有意义，只看 nps。验收线：nn 的 nps 不低于 classic 的一半；不满足时先做剖析再继续（候选：`nn_update` 只对编号确实变化的项更新、把 `F` 行对齐）。
- [ ] **Step 6:** 提交。

### Task 4: Rapfi 数据管线

**Files:**
- Create: `training/openings.py`, `training/rapfi_selfplay.py`, `training/dataset.py`, `tests/test_training_data.py`, `tests/fixtures/rapfi-selfplay-sample.txt`
- Modify: `CMakeLists.txt`（CTest `training_data`）

**Interfaces:**
- Consumes: `tools/game_record.Position`（课程规则复核）；Rapfi `selfplay` 的 txt 输出，每行 `15,Renju,<着法串>,<结果>,<最佳着法>(<分数>)`。已实测：着法串是字母列加数字行（如 `H8G9H10`），结果 2 表示行棋方最终获胜、0 表示失败、1 表示和棋，终局行分数为 29999。
- Produces:
  - `openings.random_openings(count, seed) -> list[str]`：天元加 2 到 7 个距天元切比雪夫距离不超过 4 的随机点，按课程规则合法，去重。
  - `openings.from_records(paths, per_game, seed) -> list[str]`：从 `experiments/results/*/games.jsonl` 的正常结束对局里每局随机取 `per_game` 个中途局面（第 6 手到终局前 4 手之间）。
  - `openings.to_rapfi(moves: list[(row, col)]) -> str` 与 `openings.from_rapfi(text) -> list[(row, col)]`：列字母 `chr(ord('A') + col)`，行号 `row + 1`。
  - `rapfi_selfplay.py --openings FILE --games N --procs K --mean-nodes M --out DIR`：把开局分成 K 份，每个进程写 `DIR/shard-XX.txt`，`-r renju -s 15 --boardsize-min 15 --boardsize-max 15 --output-type txt -q`，`cwd` 为 `enemy/rapfi`。写 `DIR/manifest.json`（Rapfi 可执行文件和权重的 sha256、命令行、种子、起止时间）。
  - `dataset.parse_line(line) -> Sample | None`；`dataset.build(shard_paths, out_npz, val_fraction=0.05, seed=1) -> dict`（统计）。`.npz` 字段：`board` uint8 [N,15,15]（0/1/2），`side` uint8（1/2），`move` int16（`row*15+col`），`result` uint8（1 = 行棋方胜，0 = 负），`eval` int16（截断到 ±30000），`game` int32，`split` uint8（0 训练，1 验证，按 `game` 划分）。
  - 规则换算：结果 1（和棋）按“平局计白方胜”换成白方胜。

- [ ] **Step 1:** 用 Rapfi 实际跑 6 局生成 `tests/fixtures/rapfi-selfplay-sample.txt`（命令写在文件旁的注释里不行，txt 无注释；命令记在测试文件的文档字符串里），并手工在末尾追加一行截断的行和一行着法串非法的行。
- [ ] **Step 2: 写失败的测试** `tests/test_training_data.py`：
  - `from_rapfi(to_rapfi(m)) == m`；`to_rapfi([(7,7),(8,6)]) == "H8G9"`。
  - `random_openings(200, 1)` 每个都以天元开头、按课程规则可逐手落下、互不相同；同一种子两次结果相同。
  - 解析样本文件：坏行数等于 2，其余行全部解析成功（Review Focus 4）；每个样本的 `move` 在该局面按课程规则合法（Rapfi 与课程裁判一致性的回归检查）；同一局内 `result` 随行棋方交替翻转；终局行 `eval == 29999` 且 `result == 1`。
  - 构造一行结果为 1 的和棋样本：白方行棋时 `result == 1`，黑方行棋时 `result == 0`。
  - `build` 输出里同一 `game` 的样本 `split` 相同；完全相同的（局面，行棋方）只保留一份。
- [ ] **Step 3:** 运行，预期失败。
- [ ] **Step 4:** 实现。局的边界：着法串不是上一行着法串加一手时开始新的一局。
- [ ] **Step 5:** 运行测试，预期通过。提交。
- [ ] **Step 6: 生成第 0 代数据。** 开局：`random_openings(30000, 20261206)` 加 `from_records` 每局 3 个（现有约 1,000 局）。先确认 Rapfi 接受 6 手以上的长着法串当开局，不接受就只用前者。`--games 33000 --procs 8 --mean-nodes 20000`（方差 2000，最小 5000）。预计 1.5 小时内完成。完成后 `dataset.build`，把样本数、局数、黑白胜率、平均手数、坏行数写进 `docs/VALIDATION_V06.md`。数据文件不提交，`manifest.json` 提交到 `training/manifests/gen0.json`。

### Task 5: 浮点模型与训练

**Files:**
- Create: `training/model.py`, `training/train.py`, `training/requirements.txt`, `tests/test_model_export.py`（需要 torch，不进 CTest，手动运行）
- Create（产物）: `training/weights/gen0.npz`，并重新生成 `src/ai/nn_weights.c/.h`

**Interfaces:**
- Consumes: `patterns.board_ids` 的定义（在 GPU 上重写为张量运算）、`export.write_npz/write_c`、`intref`、任务 4 的 `.npz`。
- Produces:
  - 实施时的调整：映射网络隐藏层 256、三层；网络对八种对称天然不变（方向互换、镜像线段共用一项），所以不做对称增强；批大小 1024，30 个 epoch，OneCycle 学习率。
  - `model.LineNet(dim=32, hidden=128)`：`table() -> Tensor[COUNT, 32]`，由一个小网络把每个合法 canon 线段的 one-hot（9×4=36 维）映射成 32 维，正读和倒读的输出取平均，保证对称。`forward(board, side) -> (logit[B], policy_logits[B,225])`，被占点的走法 logit 置为 −inf。`quantize() -> dict`（上节的整数权重）。训练时可开 `fake_quant=True`：前向里对 φ、w、b 做同样的取整和截断，梯度直通。
  - `train.py --data X.npz --out training/runs/gen0 --epochs 20 --batch 4096 --lr 1e-3 --seed 1`：AdamW，余弦退火；损失 = 估值 BCE（目标 `0.5·result + 0.5·sigmoid(eval/200)`，终局分数按 ±29999 代入）+ 走法交叉熵；每个 batch 随机取八种对称之一；最后 4 个 epoch 开 `fake_quant`。每个 epoch 记录训练/验证的两项损失、验证集走法 top-1 命中率、估值符号与 `result` 的一致率，写 `log.jsonl`；保存配置、种子、数据文件的 sha256。

- [ ] **Step 1: 环境。** `python -m venv training/.venv`；经代理安装 `torch`（CUDA 12.8 的轮子，`--index-url https://download.pytorch.org/whl/cu128`）和 numpy。验证 `torch.cuda.is_available()` 为真且设备名含 5070。失败时退到 nightly 轮子；仍失败则先用 CPU 版把流程跑通并告知用户。
- [ ] **Step 2: 写失败的测试** `tests/test_model_export.py`：随机初始化的 `LineNet`，`quantize()` 后写 npz；取 64 个随机局面，`intref.evaluate` 的 `out/8128` 与 `fake_quant=True` 的浮点 `logit` 相差不超过 0.05，`intref.policy/32` 与浮点走法 logit 相差不超过 0.1；`table()` 对每个线段与其倒序给出相同向量；模型的棋型编号张量运算与 `patterns.board_ids` 在 64 个随机局面上相等。
- [ ] **Step 3:** 实现 `model.py`，测试通过。提交。
- [ ] **Step 4:** 实现 `train.py`，先在 2 万样本上跑 1 个 epoch 确认损失下降、日志齐全。提交。
- [ ] **Step 5: 训练第 0 代。** 全量数据 20 个 epoch。验证集走法 top-1 低于 35% 或估值一致率低于 65% 时不导出，先查数据和模型（这两个数是我的预期下限，不是规格要求）。
- [ ] **Step 6:** 导出 `training/weights/gen0.npz` 和 `src/ai/nn_weights.c/.h`，把 `tests/test_nn_parity.py` 的 CTest 参数改为 `gen0.npz`，重新构建，全量 `ctest` 通过。提交权重和训练记录摘要。

### Task 6: 第 0 代的测量

**Files:**
- Create: `experiments/configs/course-v06gen0-v053-dev.json`, `docs/VALIDATION_V06.md`（补全）
- Modify: `README.md`（`--eval` 一行说明）, `src/main.c`（版本号 0.6.0-dev）, `tests/test_protocol.py`（版本号）

**Interfaces:**
- Consumes: `baselines/v0.5.3/gomoku.exe`；`data/openings/course-dev.json`（开发集，不是保留开局）；`tools/arena.py --jobs 4`。

- [ ] **Step 1:** `tools/tactics.py` 的课程规则题目加 `use_nn: 1` 再跑一遍，记录通过数。没通过的题目逐个看是估值问题还是排序把关键着法挤出了候选。
- [ ] **Step 2:** `--mode bench --depth 8` 的 nps 和节点数（classic 与 nn），与任务 3 的随机权重结果并列。
- [ ] **Step 3:** 对局：`build/gomoku.exe --eval nn` 对 `baselines/v0.5.3`，课程规则，满盘计白胜，每步 1000 ms，开发集 50 个开局对共 100 局，`--jobs 4`，期间不跑别的重负载。记录得分率、按开局家族 bootstrap 的 95% 区间、执黑和执白各自得分、超时和异常局数。
- [ ] **Step 4:** 同样设置对 Rapfi 跑 16 局（配置同 `experiments/configs/rapfi-course-v0531.json`，换本方命令），与 v0.5.3.1 的 3 胜 13 负、执白 0/8 对比。
- [ ] **Step 5:** 把结果和判断写进 `docs/VALIDATION_V06.md`：得分率区间下界超过 50% 则进入 v0.7 的循环训练；否则按落后的原因（速度、估值、排序）定下一步，并写明 12 月 13 日检查点的结论。提交并推送。
