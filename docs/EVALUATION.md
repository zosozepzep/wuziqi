# 评测、棋谱与复现

所有参赛搜索与规则代码仍为 C。以下工具仅依赖 Python 标准库，负责离线评测，不包含学习或训练。

外部弈心 2017 的配置、规则核对、败局诊断和重跑命令见 [弈心对战报告](YIXIN_EVALUATION.md)。配置中的引擎 `protocol` 默认为 `local`，设为 `yixin` 后使用独立适配器；`cwd` 相对配置 root，`options` 指定弈心资源参数，`assets` 列出相对该 cwd 的依赖文件以记录哈希。该适配器要求正数时间预算、nodes=0，规则编号和时间信息由工具设置。

独立 Python 裁判、回放工具和战术 probe 支持 freestyle / exact-five / course2025。不同规则及开局约束必须分开评测。历史 v0.4 数据应使用冻结的 `baselines/v0.4/gomoku.exe` 复现，配置中的 `build/gomoku.exe` 指向重新构建后的当前版本。

课程评测入口：

course2025 的 CLI 默认关闭 VCF；下方开关对照配置显式给 A 设置 `--vcf-depth 8`、B 设置 `--vcf-depth 0`。战术 probe 使用调用方指定的 VCF 参数，不继承主程序的课程默认配置。

```powershell
# C 与 Python 独立规则对照；包含固定图例、随机局面和局部横线穷举
python tools/check_course_rules.py --probe build/gomoku_rules_probe.exe --random 20000 --exhaustive-lines --check-filters --output experiments/results/my-course-rules.json

# VCF 获胜线路会逐个检查全部合法防守，而不只是回放主线
python tools/tactics.py --probe build/gomoku_probe.exe --suite tests/positions/course_tactics.json --output experiments/results/my-course-tactics.json

# 同一程序开关课程 VCF，8 个开局交换黑白，合计 16 局
python tools/arena.py --config experiments/configs/course-vcf-ablation.json --output experiments/results/my-course-match
python tools/replay.py experiments/results/my-course-match/games.jsonl

python tools/benchmark.py --probe build/gomoku_probe.exe --suite tests/positions/course_tactics.json --depth 4 --repeat 3 --output experiments/results/my-course-performance.json

# 同程序比较通用查询、快速查询/过滤、局部缓存三条路径
python tools/benchmark_threats.py --probe build/gomoku_probe.exe --repeat 5 --output experiments/results/my-threat-performance.json

# 16 个新开局，分别比较版本和 VCF 开关；两项实验使用相同开局，分别解释
python tools/arena.py --config experiments/configs/course-v052-v051.json --output experiments/results/my-v052-v051
python tools/arena.py --config experiments/configs/course-vcf-v052.json --output experiments/results/my-v052-vcf
```

course2025 的配置、开局文件和棋谱记录保存 `rules_options`，例如 `{"center_first":true,"white_opening":"any"}`；规则版本为 `rules_version:1`。开局文件与比赛配置不一致会拒绝运行，CLI 参数由比赛配置统一追加给两个程序，最终棋盘摘要也包含规则选项。生成开局可用 `generate_openings.py --rules course2025 --white-opening upper --seed ... --count ... --output ...`；去重按棋盘几何对称保守分组，不把不符合开局区域的旋转局面实际投入比赛。

课程棋谱另存 `board_reason`（none/five/full_board/overline/double_four/double_three）。黑棋实际下出禁手记录为 `forbidden_move`，判负并标记 `trainable:false`，不能把它伪装成正常训练棋谱；错误宣称无合法着法会由独立裁判检查。确实无合法着法时记录 `no_legal_move`，无虚构落子，同样不用于训练。截断仍是 incomplete。

## 快速操作

先按 README 构建，默认开启 `BUILD_TESTING`，同时生成 `gomoku_probe`。

```powershell
# 当前版与冻结原版：两个开局、交换黑白，节点预算固定
python tools/arena.py --config experiments/configs/smoke.json --output experiments/results/my-smoke

# 回放所有棋谱并检查最终棋盘、轮次和结果
python tools/replay.py experiments/results/my-smoke/games.jsonl
python tools/replay.py experiments/results/my-smoke/games.jsonl --show 0000-a

# 固定战术题
python tools/tactics.py --probe build/gomoku_probe.exe --output experiments/results/my-tactics.json

# 固定深度，分别启用缓存、增量状态和排序
python tools/benchmark.py --probe build/gomoku_probe.exe --depth 5 --repeat 5 --output experiments/results/my-performance.json
```

比赛输出目录必须不存在，避免覆盖历史实验。战术和性能工具的 `--output` 是单个报告文件，可用于更新自己的报告。

## 比赛配置

配置示例见 `experiments/configs/`：

| 文件 | 用途 |
| --- | --- |
| `smoke.json` | 小规模节点预算流程验证 |
| `development.json` | 8 个开发开局，100 ms，16 局 |
| `heldout-v04-v01.json` | 100 个本次保留开局，50 ms，200 局 |
| `vcf-ablation.json` | 同一新版分别开关 VCF，100 ms，16 局 |

`root` 相对于配置文件所在目录解析。程序路径和开局文件相对于该 root；命令用 JSON 字符串数组表示，不经过 shell。可以在引擎命令数组中加入 `--vcf-depth 0`、`--tt-mb 0` 等差异化开关。双方共享的尺寸、规则、深度、节点和时间参数由工具最后追加，确保资源条件一致。

`time_ms` 是引擎搜索预算；`hard_timeout_ms` 是裁判等待单条响应的硬上限，需要为进程调度、响应输出留出余量。`nodes` 用于可复现的诊断比赛，正式比较优先使用相同时间预算。`depth` 对双方相同；程序旧版本必须支持这个值。

目前裁判支持本项目的 `freestyle`、`exact-five` 和 `course2025`。棋盘判断使用独立的 Python 实现，避免直接相信任一引擎声称的胜负。每一手由裁判验证后同步给另一方。`info`/`stats` 为可选扩展，原始 v0.1 没有这些命令，工具会在退出后按顺序关联其 stderr 搜索日志。

超时、崩溃、非法落子、错误协议响应计为失败方判负，并保留原因；用于棋力分析时同时查看正常对局得分率和异常数。`max_moves` 人工截断计为 `incomplete`，不计作和棋。默认最大手数为棋盘容量，正常情况下由规则产生终局。

## 输出文件

每次比赛产生：

- `config.json`：解析后的完整命令、二进制 SHA-256、开局文件 SHA-256、预算、种子和运行平台。
- `games.jsonl`：每行一盘完整棋谱及元数据，游戏结束后立即落盘。
- `moves.csv`：每手耗时、节点、完成深度、VCF/TT 统计等；开局手没有 AI 搜索统计。
- `summary.json`：胜和负、得分率、颜色分项、异常原因、时间分位数及按开局家族分组的 bootstrap 区间。
- `logs/`：每盘每个引擎的 stderr 日志。读取线程始终排空管道，内存中只保留最近 10000 个诊断片段。

在 Windows 和支持 `/proc` 的 Linux 上，工具同时采样进程峰值驻留内存并写入 `peak_rss_bytes`；其他平台不可用时为 null。它与引擎置换表的 `tt_bytes` 是不同指标，前者还包含程序、库、堆栈等。

节点包含通用搜索和 VCF 的递归节点访问。`threat_checks` 统计实际模拟落子判胜的次数，可直接观察局部威胁缓存减少了多少重复检查。所有计数以一次 AI 决策为范围。

## 棋谱格式 v1

内部和文件坐标统一为 **0 起始、先行后列**。终端协议中的 1 起始坐标由适配器转换。

```json
{
  "schema_version": 1,
  "game_id": "0000-a",
  "opening_id": "center",
  "opening_family": "center",
  "size": 15,
  "rules": "freestyle",
  "rules_version": 1,
  "black": "a",
  "white": "b",
  "seed": 20261108,
  "engines": {"a": {"name": "candidate", "sha256": "..."}, "b": {"name": "baseline", "sha256": "..."}},
  "limits": {"time_ms": 100, "nodes": 0, "depth": 12, "hard_timeout_ms": 500},
  "moves": [{"side": "black", "row": 7, "col": 7, "source": "opening"}],
  "result": "incomplete",
  "termination": "move_limit",
  "trainable": false,
  "board_result": "ongoing",
  "position_sha256": "..."
}
```

该片段仅说明字段，省略的哈希不能直接用于回放。真实 AI 落子项还包含 `wall_ms` 和可获得的 `stats`。

`result` 使用引擎身份：`a_win`、`b_win`、`draw`、`incomplete`；`board_result` 使用棋色：`black_win`、`white_win`、`draw`、`ongoing`。发生判负时，棋盘可能仍为 ongoing。`trainable` 只是数据质量标记：正常结束为 true，异常与截断为 false，当前没有任何训练程序读取它。

## 开局与独立性

开发集为 `data/openings/dev.json`。本次保留集为 `heldout.json`，使用种子 741103 生成，在生成时排除开发集的旋转、镜像等价局面；双方在同一开局分别执黑一次。

```powershell
python tools/generate_openings.py --seed 975311 --count 100 --exclude data/openings/dev.json --exclude data/openings/heldout.json --output data/openings/next-heldout.json
```

生成器根据带棋色的最终开局局面做八种对称规范化，为其计算 family。报告按 family 整组重采样，避免把交换颜色的一对棋局当作两个独立开局。

保留集在首次查看结果后就属于已查看数据。后续如果根据这些结果调参，应另外生成新开局作确认实验。单个确定性对手、有限的开局分布与有限样本都限制结论的外推；不能从本次胜率直接推断校内排名。

## 固定局面与性能对照

`tests/positions/suite.json` 把战术题和性能局面分开。战术题声明棋色、规则、可接受落点及理由；部分题是独立分析局面，不要求历史落子数平衡，不能直接当作完整比赛棋谱使用。

`gomoku_probe` 读取简单文本局面：首行为 `size side rules`，后接 N 行 `.`/`X`/`O`。可选参数依次为：深度、TT MiB、排序开关、增量开关、VCF 深度、VCF 节点、总节点、毫秒预算、天元首手开关、白首手区域（0=any、1=upper、2=lower）。最后两项供 course2025 使用；Python 包装从题目 rules_options 转换。输出为 JSON，包括落点、分数、时间、计数和 VCF 线路。

v0.5.2 在上述数字参数后增加 `fast_threats`（0/1），并支持末尾 `--vcf-only`，只运行独立 VCF，避免把后续普通搜索耗时混入算杀计时。Python 包装对应题目的 `fast_threats` 和 `vcf_only` 字段。新增 JSON 计数包括快速查询次数、VCF 候选数/过滤数/实际落子数。旧 probe 的参数上限不同，复现旧版请使用对应快照中的工具源码。

性能工具在同一个 v0.4 程序中逐项关闭/打开功能，校验固定深度分数相同，再比较重复运行的时间和计数。`reference` 是 v0.4 的完整重算路径，不是冻结的 v0.1 二进制；两者不能混称。低于毫秒的结果受计时粒度影响，以更深或多次测量辅助判断。

## 冻结的原版

`baselines/v0.1/manifest.json` 记录源码压缩包和 Windows 程序的校验值。原版 `source.zip` 不依赖当前新增头文件，可以独立解压、CMake 构建。原始程序不支持新版分析和性能开关，但支持比赛所需的 play/genmove/quit。

可执行文件及生成的实验结果被 `.gitignore` 忽略，分发时需要显式保留它们，或者从源码快照重新构建。换编译器后重新构建的程序哈希可能不同，新的比赛配置仍会记录实际哈希。不要覆盖原版快照来伪装成同一个基线。
