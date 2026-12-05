# v0.5.2 威胁查询优化验证报告

日期：2026-11-08。平台：Windows 11 x64、GCC 15.2 / MinGW、C99、CMake + Ninja Release，Python 3.13.5。

本版优化课程规则下的重复威胁查询，保持原有搜索策略和手工评分。固定任务的落点、分数及节点数一致，两个普通搜索局面的中位耗时从 557/290 ms 降到 135/53 ms。100 ms 新开局对局中，v0.5.2 对冻结 v0.5.1 为 22 胜 10 负；本版 VCF 开启对关闭为 20 胜 12 负。两组各 32 局，均正常结束并通过独立回放。

没有引入棋谱学习、强化学习或开局库。AI、规则和协议继续分层。

## 实现与默认配置

- `RuleSet.is_winning_move` 是可选的精确查询，等价于“此手合法且落下后己方获胜”。课程规则先检查开局约束，再检查四条线；因为黑棋恰好五子优先于禁手，不必为了判定非胜点递归分析假活三。
- `RULES_LOCAL_WIN_POINTS` 只声明一步胜点可局部更新。课程规则的一般合法性仍需递归判断，未声明 `RULES_LOCAL_LINES`，未缓存一般禁手结果。
- AI 随落子更新四条线上的胜点，撤销时恢复胜点、计数、评分和哈希。
- `RuleSet.may_create_threat` 提供 VCF 必要条件过滤：在当前没有己方一步胜点时，合法冲四必须存在含本手的五格窗口，其中有三枚已有己子及一个后续补点。黑棋还排除补点后只能长连的窗口。通过过滤不等于合法或必胜，保留候选仍完整判禁手并搜索。
- `--fast-threats 0|1` 默认 1；设为 0 关闭新增快速查询、课程胜点缓存及 VCF 过滤。无禁手/恰好五子的原有缓存仍由 `--incremental` 控制。
- 新增 `fast_win_checks`、`vcf_candidates`、`vcf_filtered`、`vcf_attack_checks` 计数，可从 stderr、协议统计和分析 JSON 查看；原 `threat_checks` 仍统计实际模拟落子的通用规则判胜次数。

课程 CLI 的 VCF 仍默认关闭，使用 `--vcf-depth 8` 开启。新实验已显示收益，但样本仅来自 16 个开局家族及同一引擎对手，尚未完成规划中的多对手、更大规模确认。C API 的 `ai_default_limits()` 仍为通用 VCF 深度 8，调用者可按规则选择配置。快速威胁优化不依赖启用 VCF，默认普通搜索也能受益。

## 正确性与构建

最终代码的 13 组 CTest 全部通过：

| 范围 | 测试组 |
| --- | --- |
| 核心、普通搜索与协议 | `core_and_ai`、`advanced_search`、`protocol_integration` |
| 历史课程规则及交互 | `course_rules`、`course_terminal` |
| 裁判、记录和固定战术 | `course_tools`、`arena_and_records`、`tactical_fixtures`、`course_tactics` |
| 独立规则与 VCF 证明 | `course_rule_differential`、`course_vcf_proofs` |
| 新优化等价性 | `threat_optimizations`、`threat_search_equivalence` |

新增 C 测试覆盖三种白方开局区域下，逐手落子/撤销后的胜点缓存与完整重算一致，棋盘、哈希和评分恢复，以及固定深度的落点、分数、节点和完成深度一致。Python 测试比较全部 12 个课程夹具及 20 个种子开局（种子 20261110）的独立 VCF，状态、主线和递归节点相同，所有找到的胜线由独立裁判验证合法防守。

另完成 Debug 下的 GCC `-fanalyzer -Wconversion -Werror` 构建检查，无告警。本轮没有运行 ASan/UBSan。

完整独立规则检查：**26,729 / 26,729 通过**，包括 168 个固定对称夹具、20,000 个随机局面查询、6,561 个局部横线配置。除合法性、禁手和终局外，还检查快速胜点谓词；对 7,992 个满足检查前提的被过滤候选，Python 裁判独立模拟落子，未发现其产生一步胜点。

这不是全棋盘穷举证明。两份裁判采用不同实现，但共享同一份历史课程规则解释；今年要求仍需单独核对。

原始数据：[规则检查](../experiments/results/course-rules-v052.json)。

## 固定任务性能

同一 `gomoku_probe.exe`，每种配置重复 5 次。VCF 深度 4、节点上限 10,000；普通搜索深度 4、VCF 关闭；均无总时间/节点限制，TT 和排序开启。

VCF 对比三种模式：通用查询（fast=0、incremental=1）、快速查询加过滤（1、0）、再启用局部缓存（1、1）。普通搜索比较（0、1）和（1、1）。所有模式的 VCF 状态、主线及递归节点一致；普通搜索落点、分数、深度及节点一致。

下表为中位耗时，优化后指快速查询、过滤和缓存均启用：

| 局面/任务 | 通用查询 | 优化后 | 递归节点 |
| --- | ---: | ---: | ---: |
| `course_avoid_same_line_double_four` / VCF | 288 ms | <1 ms | 5 |
| `course_avoid_double_three` / VCF | 58 ms | <1 ms | 1 |
| `course_quiet` / VCF | 61 ms | <1 ms | 1 |
| `course_middle` / VCF | 56 ms | <1 ms | 1 |
| `course_quiet` / 普通搜索 | 557 ms | 135 ms | 1,926 |
| `course_middle` / 普通搜索 | 290 ms | 53 ms | 1,081 |

`<1 ms` 表示报告中毫秒计时中位数为 0，不是没有计算成本；部分优化后样本为 1 ms。计时包含搜索状态初始化，未包含进程启动和文本输入输出。不能从小于计时粒度的值计算可靠加速倍数。

同方向双四避让局面的 VCF 在各模式均为 5 个递归节点，原路径实际试探 1,092 手，执行 477,224 次通用判胜；过滤后排除 1,088 个候选，只试探 4 手。无缓存的快速查询次数为 3,938，启用缓存后为 1,090。这说明仅统计 VCF 递归节点会掩盖扫描候选和重复规则查询的成本。

普通搜索 quiet/middle 的通用查询分别为 706,438 / 407,430 次；优化后改为 191,910 / 100,092 次快速查询。两个局面的搜索耗时约减少 76% / 82%，这只是固定夹具上的测量，不能外推为所有棋局均有同样收益。

完整样本：[性能 JSON](../experiments/results/threat-performance-v052.json)。

## 同限时对局

两组实验顺序执行，避免彼此争用 CPU。均使用 15×15 `course2025`，黑首手天元、白首手不限，单步搜索预算 100 ms、深度上限 12、无节点上限，外层响应硬上限 500 ms。16 个开局各交换颜色一次，共 32 局。

开局为 `course-confirm-v052.json`，种子 520811，生成时排除了旧 `course-dev.json` 的旋转/镜像家族；未根据本轮结果调参。两组使用同一份开局，因此不能合并成 32 个独立开局或 64 个独立样本。现在这些开局已被查看，下一轮调参后的确认需要新的保留集。

| 比较（A 对 B） | A 胜/和/负 | A 得分率 | 95% 家族 bootstrap 区间 | A 执黑/执白得分 |
| --- | --- | ---: | --- | --- |
| v0.5.2 对冻结 v0.5.1，均关闭 VCF | 22 / 0 / 10 | 68.75% | 53.13%～81.25% | 13/16、9/16 |
| v0.5.2 VCF 8 对 VCF 0 | 20 / 0 / 12 | 62.50% | 53.13%～75.00% | 10/16、10/16 |

区间按整组开局家族重采样，16 组、固定种子 1729、10,000 次 bootstrap。区间反映这份开局分布的采样变化，不涵盖多次运行的系统调度差异、其他时限、其他规则或其他程序风格。本轮支持优化和 VCF 的积极效果，但没有完成规划中的多对手晋级条件，不用于预测校内排名。

两组各 32 局全部 `normal`，没有非法落子、崩溃、协议错误、硬超时或人工截断；64 盘棋谱均由独立 Python 裁判回放通过。

| 引擎/比较 | 每手耗时中位数 | p95 | 最大值 | 峰值 RSS 字节 |
| --- | ---: | ---: | ---: | ---: |
| v0.5.2 / 新旧对局 | 99.452 ms | 99.916 ms | 100.303 ms | 8,601,600 |
| v0.5.1 / 新旧对局 | 99.521 ms | 99.833 ms | 100.369 ms | 6,508,544 |
| v0.5.2 VCF 开 / 开关对局 | 99.469 ms | 99.812 ms | 100.315 ms | 8,572,928 |
| v0.5.2 VCF 关 / 开关对局 | 99.517 ms | 99.788 ms | 100.308 ms | 8,630,272 |

耗时是外层请求/响应测量，包含输出和调度，不是仅引擎内部计时。搜索预算是协作式检查，略超 100 ms 不等于超过本次 500 ms 裁判硬上限。正式接入仍需按实际限时配置余量。

原始记录：[新旧对局汇总](../experiments/results/course-v052-v051/summary.json)、[VCF 对照汇总](../experiments/results/course-vcf-v052/summary.json)。同目录包含解析后的配置、逐手统计、棋谱和 stderr 日志。

## 复现与版本标识

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
python tools/check_course_rules.py --probe build/gomoku_rules_probe.exe --random 20000 --exhaustive-lines --check-filters --output experiments/results/course-rules-v052-rerun.json
python tools/benchmark_threats.py --probe build/gomoku_probe.exe --output experiments/results/threat-performance-v052-rerun.json
python tools/arena.py --config experiments/configs/course-v052-v051.json --output experiments/results/course-v052-v051-rerun
python tools/arena.py --config experiments/configs/course-vcf-v052.json --output experiments/results/course-vcf-v052-rerun
python tools/replay.py experiments/results/course-v052-v051-rerun/games.jsonl
python tools/replay.py experiments/results/course-vcf-v052-rerun/games.jsonl
```

实时时限比赛可能因调度而产生不同落点和结果。复现原始数据须保留实际被测二进制；重编译后以工具记录的新哈希为准。

| 文件 | SHA-256 |
| --- | --- |
| v0.5.2 `gomoku.exe` | `0f2151252c463069d56db6ad4d7dc17ce354433d9fafe88f8b80f9d9eb02cdd8` |
| v0.5.1 冻结 `gomoku.exe` | `326be7da3e4af1e762ed5404448c3c996641c84b1ebea77f9d56ca50f403447f` |
| `gomoku_probe.exe` | `c36f5aadba9354576f1ecd4456bf6c6ad7e539fa2003d47d8973e1a76173f78f` |
| `gomoku_rules_probe.exe` | `f27e68b37b8db96b7aec76b81574a97717f5a8fe6963710144540ac2495917b7` |
| `tools/course_referee.py` | `31cf43d1c922d18497cc5e11996875544acd95f953452bf2b4509b50f0d63f48` |
| 新开局 JSON | `de516eb0cb04b7165543545b05e9f6dfd0bb35d8785fdc471954a7cec5369c8a` |

`baselines/v0.5.2/` 保存源码 ZIP、主程序和逐文件哈希清单，旧 v0.4、v0.5、v0.5.1 快照保持不变。实验原始输出位于 `experiments/results/`，不包含在源码 ZIP 内，分发时需另行保留。源码 ZIP 包含本报告、实验配置和开局，解压后可重新构建探针工具。

后续优先增加其他风格对手、更长时限和新开局的对照，检查 VCF 的时间分配及普通搜索漏招，再决定下一项算法调整。
