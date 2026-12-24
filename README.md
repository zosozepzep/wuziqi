# C11 五子棋引擎（Stage 22 / `Mix192-P6-Pol4`）

纯 **C11** 实现的 15×15 连珠禁手 / 无禁手五子棋引擎，无第三方运行时库依赖，支持 **AVX2（通用兼容）**、**256 位 AVX-VNNI（Intel 12~14 代 / Core Ultra）** 与 **AVX-512 VNNI（Zen 4/5、Intel 10 代+ 台式机）** 多种 SIMD 指令集加速，并支持 **LTO + 两阶段 PGO** 反馈优化编译。

### 核心特性一览（Stage 22 已实测通过）
- **量化 NNUE 神经网络（`Mix192-P6-Pol4`）**（[nn.c](src/ai/nn.c)、[model.py](training/model.py)）：192 维 9 格线型增量特征 + 双尺度 **6 阶段估值头**（`384→128→64→1`）+ **4 阶段** 64 通道 5×5 对称环空间卷积策略头（O(1) 阶段查表，不增加推理指令）；基于 **779.1 万条**严格 D4 互斥对局数据（含 **155.3 万条** Rapfi Multi-PV 5 软标签与 36k 精标 P1/P2 中后盘样本，`mix192-p6-pol4-stage22.npz`）训练，C 端与 Python 参考实现 **300/300 局面逐位一致**。
- **整型增量推理与底层性能优化**：`int16` 寄存器合并增量更新 + `uint8_t cell_h` 激活缓存 + AVX-512 VNNI / 256 位 AVX-VNNI `vpdpbusd` 64 路空间卷积 + Value MLP 4 路寄存器展开 + **Lazy NN Update** + `NN_FLAG_WIN` 位 O(1) 一步胜预筛（`fast_win_checks -98.0%`）+ 256 步时钟节流，三种 SIMD 配置的两阶段 PGO 编译均零警告通过 22/22 `ctest`（500ms 4t `renju-26` 基准：**1,826.2k NPS** AVX-512 VNNI / **1,665.1k NPS** AVX-VNNI / **1,500.7k NPS** AVX2；Ryzen 7 9700X `1t→8t` 扩展达 **7.44× / 2.82M NPS**）。
- **多核搜索 + 64B 4 槽位原子 TT + 攻防 DF-PN 协同**：C11 64 字节对齐 **4 槽位**持久化共享置换表（最高 1024 MiB）+ Lazy SMP 主-从线程已排除根着法实时同步与多线程最优着法筛选 + `safe_move_proven` 分级防守 VCT 复核与活三威胁感知候选收缩 + 3 号线程并行 14.6MB 持久化表 DF-PN 深层算杀 + ProbCut / Singular Extension / 威胁分级 LMR / PV 叶子零 NN 轻量 VCF。
- **微秒级大容量外挂 D4 对称开局库**：统一采用外挂 `GBK1` 二进制不对称多分支开局库（16-bit 前缀桶索引 + 静态表 + 流式加载，支持最高 2,000 万条快速查表）；正式推荐库 `--book data/books/renju-asym-s21-m1-500k-final.gbook`（**509,508 条** / 8.15 MB / `max_ply=24`，26 定式执白主线无已知必败漏洞，未传 `--book` 即不使用外挂开局库）。
- **对战 4 线程 + 512MB Hash + 开局库版弈心 2017 实测战绩**（Stage 22，`--jobs 2`，全 202 局 0 超时 / 0 `protocol_error`）：
  - **100 局 1s 不使用外挂库均衡开局（`course-balanced-v08`，1000ms 4t）**：**72 胜 28 负（72.0%，95% CI `[64.0%, 80.0%]`，等效 +164 Elo，`WW=24 / WL=24 / LL=2`）**——**执黑 36/50（72.0%）、执白 36/50（72.0%）**，均深 13.30 / `sel 35.37` / **1,777.9k NPS**；
  - **50 局 3s 正式步时不使用外挂库测试（`course-balanced-v08`，3000ms 4t / 256MB TT）**：**31 胜 19 负（62.0%，95% CI `[50.0%, 74.0%]`，等效 +85 Elo，`WW=8 / WL=15 / LL=2`）**——执黑 15/25（60.0%）、执白 **16/25（64.0%）**，均深 15.07 / `sel 39.20` / **1,681.0k NPS**（150 局纯搜索合计 **103-47 / 68.7%**）；
  - **52 局连珠 26 定式（`renju-26` + 509k 正式外挂库，1000ms 4t）**：**42 胜 10 负（80.8%，95% CI `[71.2%, 90.4%]`，等效 +249 Elo，`WW=16 / WL=10 / LL=0` 全程无同开局双败）**——执黑 **25/26（96.2%）**、执白 **17/26（65.4%）**，**1,968.9k NPS**。

详细演进路线与历代消融数据见 [项目规划](docs/PROJECT_PLAN.md)，历史基线与规则契约见 [课程参考说明](docs/COURSE_REFERENCE.md)、[评测工具说明](docs/EVALUATION.md) 与 [弈心对战报告](docs/YIXIN_EVALUATION.md)。

## 快速开始

需要支持 C11 的编译器与 CMake（当前已在 Windows / MinGW GCC 15.2 / Ninja 下完整实测验证）。

### 1. 默认构建（AVX2 + LTO，兼容绝大多数笔记本/台式机）

```powershell
cd D:\projects\wuziqi
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --output-on-failure -C Release
.\build\gomoku.exe --mode course
```

### 2. 多指令集 SIMD 与两阶段 PGO 编译（纯 CMake，零 Python 依赖）

不同 CPU 平台的 SIMD 指令集通过 CMake 选项切换（均默认开启 LTO）：
- 支持 AVX-512 的台式机（Zen 4/5、Intel 10 代+）：`-DGOMOKU_ENABLE_AVX512=ON`
- Intel 12~14 代 / Core Ultra（如 i9-14900HX）：`-DGOMOKU_ENABLE_AVX512=OFF -DGOMOKU_ENABLE_AVXVNNI=ON`
- 通用兼容配置（纯 AVX2）：默认即可（两者均为 `OFF`）

纯原生 CMake 两阶段 PGO 编译步骤（以 AVX-512 为例，替换对应 SIMD 参数即可切换）：

```powershell
# 1) 构建插桩版本（-fprofile-generate）
cmake -S . -B build-avx512-pgo -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DGOMOKU_ENABLE_AVX512=ON -DGOMOKU_ENABLE_LTO=ON -DGOMOKU_PGO=GENERATE
cmake --build build-avx512-pgo --config Release --target gomoku gomoku_nn_tests

# 2) 直接运行原生 C 程序采集真实搜索与 NN 分支剖析数据（.gcda）
.\build-avx512-pgo\gomoku.exe --mode selfplay --rules renju --eval nn --modern-search 1 --threads 4 --tt-mb 64 --time-ms 150 --depth 32 --stats 0
.\build-avx512-pgo\gomoku.exe --mode bench --rules renju --eval nn --modern-search 1 --threads 4 --tt-mb 64 --depth 11
.\build-avx512-pgo\gomoku_nn_tests.exe

# 3) 基于采集的剖析数据重新编译最终产物（-fprofile-use + LTO）
cmake -S . -B build-avx512-pgo -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DGOMOKU_ENABLE_AVX512=ON -DGOMOKU_ENABLE_LTO=ON -DGOMOKU_PGO=USE
cmake --build build-avx512-pgo --config Release

# 带 50.9 万条正式外挂开局库启动课程对战（默认 4 线程、NN 评估、现代搜索）
.\build-avx512-pgo\gomoku.exe --mode course --book data/books/renju-asym-s21-m1-500k-final.gbook --tt-mb 256
```

> 可选开发辅助：本地如已安装 Python 3，也可用 `tools/build_pgo.py` 自动串联上述三步（该脚本仅封装 `cmake` 与原生 `gomoku.exe` 调用，不是编译或运行依赖，且仅使用公开连珠 26 定式采样）：
> `python tools/build_pgo.py --build-dir build-avx512-pgo --avx512 ON`（或 `--avx512 OFF --avxvnni ON` / `--avx512 OFF`）。

如果没有 Ninja，可在新的构建目录使用 MinGW Makefiles（`-G "MinGW Makefiles"`）；Linux/macOS 可直接使用默认 Makefile 生成器（时钟与 pthread 线程适配代码已提供，目前主要在 Windows/MinGW 实测验证）。

推荐用 `--mode course`：15×15，默认玩家执黑先行，输入 **H8**，字母从左到右、数字从下到上。`X/O` 为黑白子，`x/o` 标记末手；支持 `undo`、`new`、`swap`、`save <file>`、`load <file>`、`replay [file]`、`resign`、`help`、`quit`，终局后仍可保存棋谱、复盘或重开。`--human white` 为 AI 先手，`--mode pvp` 为双人对战。白方首手区域默认为不限，可用 `--white-opening upper|lower` 配置，该条历史要求仍需确认。

不指定模式时保留原调试人机模式：15×15、无禁手，输入 **行号 列号**，范围从 1 开始。例如 `8 8` 表示天元。

人机模式命令：

| 输入 | 含义 |
| --- | --- |
| `8 8` | 落在第 8 行、第 8 列 |
| `undo` | 撤销上一轮人类和 AI 的落子；只有一手时撤销一手 |
| `new` | 用原有配置重新开始 |
| `help` | 显示帮助 |
| `quit` | 退出；输入结束也会退出 |

原 `human` 模式在胜负或和棋产生后结束进程；`course`、`pvp` 和文本协议模式保留进程，可以在终局后悔棋或新建一局。

```powershell
# 玩家执白，AI 先行
.\build\gomoku.exe --human white

# 限时 500 毫秒，最多搜索 6 层
.\build\gomoku.exe --time-ms 500 --depth 6

# 不限时间，限制节点数，便于重复对比版本
.\build\gomoku.exe --mode selfplay --depth 3 --time-ms 0 --nodes 500

# 小棋盘快速自我对战
.\build\gomoku.exe --mode selfplay --size 9 --time-ms 0 --nodes 300

# 切换另一套胜负规则
.\build\gomoku.exe --rules exact-five

.\build\gomoku.exe --help
```

## 模块边界

```text
include/gomoku/        对外 C 接口
src/core/board.c       棋盘存储，放置和移除棋子
src/core/rules.c       抽象规则接口及公共包装
src/core/game.c        轮次、合法落子、结果、历史和悔棋
src/rules/line_rules.c 具体胜负规则
src/rules/renju_rules.c 历史课程禁手、开局与胜负规则
src/ai/evaluate.c     传统棋型评分与候选点排序
src/ai/nn.c           192 维双尺度 6-Phase Value / 4-Phase Policy Mix7 量化 NNUE 推理（AVX-512 VNNI / AVX-VNNI / AVX2 / 标量）
src/ai/nn_weights.c   编译内置量化权重（training/export.py 自动生成）
src/ai/external_book.c 外挂 GBK1 二进制不对称开局库加载与 16-bit 前缀桶亚微秒查表（最高支持 2,000 万条）
src/ai/search.c       Lazy SMP 多核 Alpha–Beta、PVS/LMR/ProbCut/SE、排除着法同步/活三收缩与攻防 DF-PN 协同
src/ai/position.c     增量哈希、邻域、`NN_FLAG_WIN` 一步胜点预筛与 Lazy NN Update 延迟增量同步
src/ai/transposition.c C11 64B 对齐 4-slot 原子共享持久化置换表（支持最高 1024 MiB 与软件预取）
src/ai/vcf.c          连续冲四搜索（含内部叶节点零 NN 极速 VCF）
src/ai/vct.c          19-bit 持久化表 DF-PN 连续威胁算杀（精确相交防守域裁剪）
src/adapters/         调试终端、课程终端和示例文本协议
src/platform/clock.c  单调时钟的系统适配
src/main.c            参数解析与模块组装
training/             PyTorch GPU 训练（Dropout/EMA/QAT）、不对称建库与量化导出工具
tests/                22 组 C 核心测试与 Python 端到端 / 300 局面 bit-exact 一致性测试
tools/                多进程对战（arena）、8 并发五项式 SPRT（sprt.py）、PGO 构建（build_pgo.py）
data/openings/        开发开局、连珠 26 定式与均衡评测开局集
data/books/           外挂不对称开局库（正式推荐 renju-asym-s21-m1-500k-final.gbook，509,508 条）
baselines/v0.1/       原版源码快照、程序及校验值
baselines/v0.4/       已完成 200 局评测的非学习基线快照
baselines/v0.5/       历史课程规则与终端版本快照
baselines/v0.5.1/     独立裁判与可选课程 VCF 版本快照
baselines/v0.5.2/     快速威胁查询与 VCF 候选过滤版本快照
baselines/v0.5.3/     搜索修复、着法生成提速与 2026 规则适配版本快照（评测对手）
baselines/v0.5.3.1/   同上，课程模式默认深度改为 12（保底参赛版本）
baselines/v0.6-gen0/  第 0 代网络（Rapfi 自对弈数据蒸馏）
baselines/v0.7-gen1/  第 1 代网络（加入本方实战局面）
baselines/v0.7.0/     课程模式默认使用第 1 代网络
baselines/v0.7.1/     同 v0.7.0 的搜索和网络，课程模式默认不打印搜索统计行（参赛用）
```

依赖关系由 CMake 独立库目标约束：

```mermaid
flowchart TD
    Main[main：组装与参数] --> Adapters[adapters：终端 / 文本协议]
    Main --> Rules[具体规则]
    Main --> Clock[平台时钟]
    Adapters --> AI[AI 搜索与评分]
    Adapters --> Core[core：棋盘 / 对局 / 规则接口]
    AI --> Core
    Rules --> Core
```

AI 不引用具体规则实现，不读取标准输入、不输出日志、不直接调用系统时钟。具体规则不引用 AI 或协议。`main.c` 负责选择实现和注入依赖。

### 换对战协议

在 `src/adapters/` 中新增适配器，将外部消息转换为 `game_play()` 等调用，需要 AI 落子时调用 `ai_choose_move()`。适配器负责坐标换算和输出格式；不要把解析逻辑放进搜索代码。

当前 `Game` 负责黑方先行、双方交替落一子、历史记录和终局锁定。如果后续比赛采用交换开局、多阶段选边等流程，需要扩展对局控制层；不必把流程放进 AI 搜索中。

### 换规则

实现 `RuleSet` 的两个回调：

- `is_legal(board, move, side, context)`：判断落子是否合法。
- `result_after_move(board, move, context)`：接收已落子的棋盘，判断此次落子后的结果。

两个回调都应为确定性的只读函数，不能修改棋盘或 `context`。规则对象及其上下文必须在对局和搜索期间一直有效。

可选 `is_playable` 区分“可输入但落下即判负”和 AI 合法着法；`position_result` 检查无历史棋盘，避免重判旧棋子的禁手；`no_moves_result` 定义无合法着法的结果。未使用的回调置 0，契约见 [课程参考说明](docs/COURSE_REFERENCE.md)。

新增规则的 `capabilities` 默认设为 0，AI 会使用通用规则回调。只有确实满足“空位即可落子、只放置不提子、胜负只依赖落点四条线、不依赖历史”的实现才能声明 `RULES_LOCAL_LINES`，启用局部威胁缓存和 VCF。禁手规则不能直接沿用此标志；需要重新评估或扩展能力约定。

`RULES_STABLE_WIN_POINTS` 单独表示：对方一次落子除了占据胜点，不能使原有合法一步胜点失效。它允许 VCF 做强制防守推断，不允许局部缓存一般禁手。renju 因“五连优先”满足此约定，但不设置 `RULES_LOCAL_LINES`。

`RULES_LOCAL_WIN_POINTS` 只保证“一步获胜”这个判断依赖落点四条线，不保证一般合法性局部化。renju 声明此能力，提供 `is_winning_move` 的精确快速实现，以及 `may_create_threat` 的必要条件过滤。后者只能排除不可能制造下一手胜点的走法，不能代替禁手或必胜验证。未提供回调的自定义规则继续使用通用路径。

当前支持 5～19 的棋盘尺寸，以及：

- `freestyle`：黑白均无禁手，连续五子或以上获胜。
- `exact-five`：黑白均无禁手，只有某个方向恰好连续五子获胜；长连本身不获胜。
- `renju`：CLI 固定 15×15；黑棋三三、四四、长连禁手，恰好五子优先；白棋五子或长连获胜。默认黑棋首手天元，白棋首手区域可配置。

`exact-five` **不是连珠禁手规则**。`renju` 按历史课程定义实现禁手，含递归假活三；不宣称覆盖完整 RIF 开局、交换或申诉规则。

本版针对放置棋子、连线获胜的五子棋。双必胜点战术判断假设单步只能放置一子，不能提子或同时占据多个点。带提子等不同游戏机制还需要相应扩展搜索状态和战术逻辑。

### 单独调用 AI

```c
#include "gomoku/ai.h"
#include "gomoku/game.h"
#include "gomoku/line_rules.h"

Game game;
SearchResult result;
SearchLimits limits = ai_default_limits();
game_init(&game, 15, rules_freestyle());

limits.max_depth = 4;
limits.node_limit = 10000;
/* 默认不启用时间限制；启用时需要注入单调毫秒时钟 now_ms。 */
if (ai_choose_move(&game.board, game.to_move, game.rules,
                   &limits, NULL, &result) == AI_OK) {
    game_play(&game, result.move);
}
```

内部坐标从 **0** 开始，适配器展示的坐标从 **1** 开始。AI 会复制一次棋盘作为搜索工作区，之后采用落子与撤销，不修改调用方的棋盘。

用 `board_init()` 和 `board_place()` 构造独立分析局面时，调用方负责确保导入棋盘的一致性以及执棋方正确；AI 不检查历史落子数是否符合交替顺序。已结束局面会返回 `AI_NO_MOVE`。

课程禁手依赖最后一手。裸棋盘无法还原该历史，其导入检查只识别胜线；实际对局应使用 `Game` 保存和检查终局。

## 搜索过程

1. 为当前局面建立一个合法备用落点。
2. 维护或计算整个棋盘的合法一步胜点，先取胜，再应对对手的直接威胁。局部缓存只更新受落子影响的四条线，撤销时恢复原状态。
3. 根节点可运行独立 VCF，找到经过验证的连续冲四胜线时直接返回首着。否则保留时间给通用搜索。
4. 一般候选点取已有棋子周围两格内的空位。先按固定棋型规则确定候选集合，再以 TT/PV、历史与杀手着排序，避免排序暗中改变截断后的集合。
5. 使用 Negamax 形式的 Alpha–Beta 搜索并迭代加深。置换表保存分数上下界，只在剩余深度和延伸预算匹配时复用分数；其他命中可供排序。
6. 到达叶子时仍检查一步胜负；必须防守时最多额外延伸两手，减轻搜索边界处漏防的问题。
7. 遇到时间或节点上限，丢弃未完成的一轮，返回最近一次完整结果。第一轮尚未完成且没有 VCF 证明时返回合法备用落点。

置换表在每次 `ai_choose_move()` 内独立分配和释放，避免跨规则、权重、候选策略混用缓存。默认容量 4 MiB，分配失败时自动按无缓存路径继续搜索。

VCF 只探索连续冲四的强制攻防。它优先检查对手直接反击，区分 `win`、`not_found`、`unknown`、`unsupported` 和 `disabled`。`not_found` 仅表示完整检查的 VCF 范围内没有找到，`unknown` 表示深度或预算不足，都不表示整个局面必败。`SearchResult.pv` 返回一条代表性防守线路；测试会检查沿线其他防守是否也会立即失败。

默认评分包括活四、冲四、活三、眠三、活二、眠二，以及部分跳四和跳三形状。它是启发式评分，不是完整威胁证明器；连续五子、长连是否获胜以规则回调为准。

`renju` 默认启用快速胜点查询和局部胜点缓存，一般落子仍完整判禁手；VCF 可显式启用，会检查黑棋攻击和防守是否合法。唯一防守点为禁手时，以另一手合法防守展示不可避免的成五；若对方完全没有合法着法，VCF 返回 unknown，交由普通搜索判定。评分仍是手工权重。

`EvaluationWeights` 是独立结构体，可通过 `ai_choose_move()` 参数替换。未来可以在离线训练后加载权重；当前版本使用手工默认权重，没有读取或学习棋谱。

### 搜索参数与统计

| 参数 | 默认值 | 说明 |
| --- | --- | --- |
| `--size` | 15 | 5～19 |
| `--depth` | 6；课程模式 32 | 1～32；课程模式由时间预算决定何时停止 |
| `--time-ms` | 1000；课程模式 2500 | 每次搜索的毫秒预算，0 关闭。课程模式允许 1～2800，实际用时超过 3000 ms 判负 |
| `--nodes` | 0 | 所有迭代累计的搜索节点预算，0 关闭 |
| `--candidates` | 16 | 普通候选点上限，0 保留全部附近候选点 |
| `--tt-mb` | 4；课程模式 64 | 置换表容量，0～1024 MiB，0 关闭（3s 实战推荐 256） |
| `--modern-search` | 0；课程模式 1 | 开启现代搜索（PVS / LMR / Aspiration / ProbCut / SE / 持久化 TT / 攻防 DF-PN） |
| `--threads` | 1；课程模式 4 | 1～16 线程 Lazy SMP + 3 号线程并行深度 DF-PN 算杀 |
| `--book` | 无 | 可选外挂 `.gbook` 二进制开局库路径（不传时纯搜索无开局库） |
| `--ordering` | 1 | 0 关闭 TT/PV/历史/杀手着排序，固定候选集合仍保留 |
| `--incremental` | 1 | 0 使用完整重算，供正确性与性能对照 |
| `--fast-threats` | 1 | 0 关闭新增快速胜点回调、课程胜点缓存和 VCF 必要条件过滤；原有无禁手缓存仍由 incremental 控制 |
| `--vcf-depth` | 8；renju 为 0 | VCF 最多攻击方着数，0 关闭，上限 12 |
| `--vct-depth` | 0 | 冲四加活三的强制手段搜索（根节点）：己方有就走，对方有就换着法。攻击方最多着数，0 关闭，上限 12 |
| `--vct-nodes` | 10000 | 每次强制手段搜索的节点上限 |
| `--vcf-nodes` | 1000 | VCF 局部节点上限，0 关闭 |
| `--window-ordering` | 1 | 0 恢复 v0.5.2 只数连续棋子的走法排序 |
| `--keep-fours` | 1 | 0 时成四着法也受 `--candidates` 截断 |
| `--verify-wins` | 1 | 0 关闭必胜级分数的对手 VCF 复核，并恢复“必败分数提前停止” |
| `--draw-rule` | white | 仅 renju。`white` 满盘计白方胜，`draw` 记为和棋 |
| `--eval` | classic；课程模式 nn | `nn` 用编译进程序的 192 维双尺度空间卷积 NNUE 做估值与走法排序 |
| `--stats` | 1；课程模式 0 | 是否在标准错误输出每步的搜索统计行（`search depth=…`）。课程模式默认不显示，调试时加 `--stats 1` |

`--mode bench` 在三个固定局面上搜索到 `--depth`（默认 8）并输出节点数、耗时和每秒节点数，用于比较不同机器的速度。

集成到普通决策时，VCF 最多使用总节点预算的四分之一和剩余时间预算的约四分之一，同时受自己的节点上限约束；只在已有至少三枚己方棋子时尝试。VCF 的节点计入总节点数，未用完预算留给通用搜索。时间仍为协作式限制，最后一次状态更新可能跨过检查点。

必胜点、必防点和成四着法不受候选数量限制。即使 `--candidates 0`，普通候选点仍然使用邻域筛选；本版属于选择性搜索，不能保证遍历所有合法走法。

时间限制是协作式检查，并非硬实时保证。必要的棋盘检查、合法备用落点选择及规则回调需要执行完毕；系统计时精度、调度和输出也会消耗时间。正式接入裁判时，应由外层配置比裁判时限更短的搜索预算。

搜索统计输出到 **stderr**：

```text
search depth=3 nodes=500 elapsed_ms=... score=... stop=nodes
```

`depth` 表示最近完成的迭代深度；0 可能是备用落点，也可能是直接通过 VCF 获胜，需结合 `stop` 判断。`score` 从本次搜索执棋方的角度计算。`stop` 为 `depth`、`time`、`nodes`、`tactic` 或 `vcf`；通用搜索的 `tactic` 分数不代表对所有未搜索走法的完备证明。

统计还包括 `tt_hits`、`tt_cutoffs`、`threat_checks`、`eval_calls`、`line_updates`、`vcf_nodes`、`vcf` 和实际分配的 `tt_bytes`。VCF 成功时，`pv_length` 和 `pv` 可通过 C 接口获得。

`fast_win_checks` 统计快速胜点查询；原 `threat_checks` 统计完整规则模拟判胜。VCF 新增 `vcf_candidates`、`vcf_filtered`、`vcf_attack_checks`，分别为输入候选数、必要条件排除数和真正落子试探数。过滤不计作搜索节点，保留下来的走法仍经过完整规则验证。

## 示例文本协议

此协议仅用于本地调试和后续适配参考，不假定任何学校裁判协议。

```powershell
.\build\gomoku.exe --mode protocol
```

每行一个命令，区分大小写。没有启动横幅或提示符；每次响应都会刷新 stdout。

| 命令 | 响应示例 | 行为 |
| --- | --- | --- |
| `new` | `OK new` | 按原规则和尺寸重开，黑方先行 |
| `play 8 8` | `OK black 8 8 ongoing` | 为当前轮到的一方落子 |
| `genmove` | `MOVE white 7 8 ongoing` | AI 为当前方选择并执行落子 |
| `analyze` | `BEST white 7 8 ongoing` | 分析当前局面但不执行落子 |
| `info` | `INFO name=gomoku version=0.7.1 stats=1 analyze=1 vcf=1` | 查询适配器能力 |
| `stats` | `STATS depth=... nodes=...` | 查询最近一次 genmove/analyze 的统计 |
| `vcf` | `VCF win nodes=3 length=5 ...` | 单独搜索 VCF，后接若干行列坐标，不执行落子 |
| `status` | `STATUS black ongoing 2` | 下一方、结果、已有棋子数 |
| `undo` | `OK undo` | 撤销一手，可从终局恢复 |
| `show` | 见下方 | 输出棋盘 |
| `quit` | `BYE` | 正常退出 |

结果字段为 `ongoing`、`black_win`、`white_win`、`draw`。终局后的 `status` 仍输出按轮次计算的下一方，但不能继续落子。

`show` 输出 `BOARD N`，然后 N 行由 `.`、`X`、`O` 组成的棋盘，最后一行 `END`。

`new`、成功的 `play` 及 `undo` 会清除旧搜索统计，尚无有效统计时 `stats` 返回 `ERROR no_search`。独立 `vcf` 使用完整的 `--vcf-nodes` 和总预算，不受普通决策的四分之一分配约束。

错误响应为 `ERROR <reason>`，普通输入错误不改变对局，可继续发送命令。例如坐标错误为 `invalid_coordinate`，占用点为 `illegal_move`，终局继续落子为 `game_over`。过长命令会完整丢弃并报告 `line_too_long`。EOF 正常退出；程序参数错误的退出码为 2，内部运行错误为 1。

## 验证

```powershell
ctest --test-dir build --output-on-failure
```

C 测试覆盖棋盘边界、落子撤销、四方向胜负、长连差异、终局锁定和悔棋、满盘和棋、一步取胜与防守、跳四、双胜点、旋转镜像与双方颜色、搜索不修改输入、节点和模拟时钟中断、未完成搜索结果回退，以及完整自我对战。

测试还注入了“禁止指定坐标、横向三子获胜”的临时规则，检查 AI 和对局层确实使用外部规则回调。

如能找到 Python 3，CMake 自动注册使用标准库的端到端测试，验证协议状态、错误恢复、终局恢复、攻防落点、资源预算、人机入口、两套规则的完整自我对战与参数校验。不需要安装 Python 包；没有 Python 时仍可以编译主程序并运行 C 测试。

新增测试检查增量状态与完整重算的一致性、哈希撤销、置换表碰撞与胜负距离、优化开关的固定深度分数一致性，以及 VCF 防守分支、深度/节点限制与反击。独立战术题位于 `tests/positions/suite.json`。

工具测试还覆盖进程崩溃、超时、非法输出、过长输出、stderr 排空、异常棋谱标识、截断对局、开局去重和数据划分。课程性能及版本比赛结果见 [v0.5.2 验证报告](docs/VALIDATION_V052.md)，无禁手历史结果见 [v0.4 报告](docs/VALIDATION.md)；尚未接入学校裁判或与其他学生程序实战。

当前全量注册 **22 组 CTest**（`ctest --test-dir build --output-on-failure -C Release`），覆盖规则/禁手差分核对、增量状态与 Lazy NN 一致性、C 端与 Python 量化参考 **300/300 bit-exact `nn_parity`**（`training/weights/mix192-p6-pol4-stage22.npz`）、DF-PN 算杀、VCF 证明、协议集成以及弈心/Rapfi 适配器单测（`build-avx2-pgo/`、`build-avxvnni-pgo/`、`build-avx512-pgo/` 三种 SIMD PGO 构建均 22/22 通过；500ms 4 线程 `renju-26` 基准实测 `AVX-512 VNNI+LTO+PGO = 1,826.2k NPS`，`AVX-VNNI+LTO+PGO = 1,665.1k NPS`，`AVX2+LTO+PGO = 1,500.7k NPS`）。历史基线与阶段报告见 [项目规划](docs/PROJECT_PLAN.md)、[v0.5.2 验证报告](docs/VALIDATION_V052.md) 和 [弈心对战报告](docs/YIXIN_EVALUATION.md)。
