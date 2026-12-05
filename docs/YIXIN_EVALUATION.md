# 弈心对战与败局诊断

日期：2026-11-08。被测主程序为冻结的 v0.5.2。本轮新增外部引擎适配、对局和诊断工具，主程序的棋力算法尚未调整。

最重要的发现：**候选排序只识别连续棋形，导致真正的跳四落点被前 16 个候选截断；普通搜索随后给出错误的必胜级分数并提前结束迭代。** 两个真实败局已保存完整局面和独立验证的对手 VCF。下一版优先修复这一问题。

## 接入与规则核对

用户提供的 `enemy/弈心Yixin2017_May.exe` 是安装包。使用 [innoextract 1.9](https://constexpr.org/innoextract/) 提取到 `enemy/yixin2017/app/`，保留原文件和自带 License，不进行系统安装。实际运行 `engine.exe`，ABOUT 返回 `Yixin / Kai Sun / 2017 Kernal 0.6.69`。

适配器参考[官方 Yixin-Board 源码](https://github.com/accreator/Yixin-Board/blob/master/main.c)的公开通信方式，使用 START、INFO、BOARD、ABOUT、END。Yixin 的规则编号为 0=freestyle、1=standard、2=renju，不能套用其他 Gomocup 引擎的规则位掩码。内部坐标转换为 `x=col,y=row`；BOARD 按落子顺序传送，棋色 1 表示本次行动方、2 表示对手。

课程对照使用 course2025，黑首手天元、白首手不限，弈心使用 renju 模式。通过公开 YXBOARD/YXSHOWFORBID 查询，与课程独立裁判核对了 **192 个局面、7,182 个黑棋禁点判定，全部一致**。包括平衡棋子数量后的 160 个固定对称夹具查询和 32 个种子开局的空点查询。这不是两套规则完全一致的证明，也不覆盖其他开局/交换规则。

接入时修正了两项问题：

- timeout_match/time_left 设为 2147483647，会使此版本弈心在多种局面过早停止。改用 1000000 后，同一测试局面在 1 秒预算下实际计算约 770 ms，深度从 3 提升到 11；未推断其内部实现原因。
- 规则查询不能按棋盘坐标排序棋子。按官方 GUI 的黑白交替顺序导入后，初步查询的 80 个差异全部消失。

早期 `yixin-freestyle-100/`、`yixin-freestyle-1000/` 已标记 `INVALID_BUDGET.json`，仅保留为接入调试数据。初步 `yixin-rule-compatibility.json` 标记为无效导入顺序。下文仅引用修正后的 `*-validated/` 和 `yixin-rule-compatibility-ordered.json`。

## 对局设置与结果

| 项目 | 配置 |
| --- | --- |
| 棋盘 | 15×15 |
| 每手预算 | 双方均设置 1,000 ms；外层响应硬上限 2,000 ms；启动握手单独允许 5 秒 |
| 本方 | 冻结 v0.5.2，深度上限 12，16 个普通候选，TT 4 MiB |
| 弈心 | 单线程、深度上限 100、hash_size=524288、max_node=1000000000 |
| 后台思考/数据库 | 弈心 pondering=0、usedatabase=0；未通过 GUI 调用开局库 |
| 弈心时钟 | timeout_turn=1000，timeout_match=time_left=1000000；每手刷新 time_left |
| 开局 | 种子 860911，每组 8 个开局，各交换黑白一次，共 16 局 |
| 裁判 | 独立 Python 实现，每手检查合法性和胜负，保存 JSONL 棋谱、统计及日志 |

| 本方配置 | 胜 / 和 / 负 | 得分率 | 95% 家族 bootstrap 区间 | 执黑 / 执白得分 |
| --- | --- | ---: | --- | --- |
| 无禁手，默认 VCF 8 | 4 / 0 / 12 | 25.00% | 6.25%～43.75% | 4/8、0/8 |
| 课程规则，默认 VCF 0 | 6 / 0 / 10 | 37.50% | 18.75%～50.00% | 5/8、1/8 |
| 课程规则，显式 VCF 8 | 6 / 0 / 10 | 37.50% | 18.75%～50.00% | 5/8、1/8 |

**48 局全部正常结束并通过独立回放**，没有非法落子、禁手判负、崩溃、协议错误、硬超时或人工截断。课程 VCF 开关下，各开局的胜负结果也相同，部分行棋路线不同。这一小样本没有显示单独开启现有进攻 VCF 能改善对弈心的结果，课程默认配置保持不变。

| 比较 | 本方用时中位数 / p95 / 最大值 | 弈心用时中位数 / p95 / 最大值 |
| --- | --- | --- |
| 无禁手 | 999.686 / 1000.461 / 1000.538 ms | 38.160 / 970.399 / 976.842 ms |
| 课程默认 | 999.622 / 1000.370 / 1000.497 ms | 37.951 / 1028.184 / 1029.900 ms |
| 课程 VCF 8 | 999.537 / 1000.377 / 1000.560 ms | 37.911 / 1008.184 / 1029.815 ms |

这是外层实测请求响应时间。弈心大量局面提前返回，所以中位数低；需要深搜时已能接近完整预算。个别课程着法略超 1,000 ms，仍低于本次硬上限。内部日志计时有时包含额外开销，报告以外层测量为准；Yixin 的 NODE 单位为百万，0m 不代表零节点。

相同时间设置不表示相同内存或节点成本。弈心峰值 RSS 约 244 MB，本方约 9 MB；两方深度定义和内部状态复用也不同。本轮评估实际配置下的表现，不声称资源完全相同。

每组只有 8 个独立开局家族；区间由种子 1729、10,000 次家族 bootstrap 得到。开局合法，但未经棋力平衡筛选，部分开局很快产生强制胜负。交换颜色控制了身份偏差，不能消除这些开局的信息量不足。各组重复使用相近/相同开局，不能把 48 局合并为独立样本或据此推断校内排名。它们现在属于开发数据，后续确认需要新开局。

## 败局一：跳四起手排第 35，被裁掉

无禁手 `0000-a`，本方执黑，第 25 手前：

1. 默认搜索选择内部坐标 **(6,11)**，深度 7，评分 **+9,999,991**，约 136 ms 后以 `stop=tactic` 提前结束。
2. 预算从 1 秒加到 5 秒，落点、分数及 **16,414** 个节点均不变。单纯加时无法修正本例。
3. 该手之后，白方有 **5 手 VCF**：`(12,6) → (11,6) → (10,8) → (8,10) → (13,5)`。
4. 独立 Python 校验遍历了沿线 **396 个合法防守分支**，确认非主线防守也会留下立即胜点。
5. 白方第一手 `(12,6)` 形成 `OOO.O` 跳四，但普通排序分数仅 **132，排名 35**。该点在邻域范围内，却被前 16 个候选的限制排除。

取消数量截断、搜索 5 秒时，本方改选 **(4,11)**，完成深度 5、评分 +4,158。对手在相同 VCF 深度/节点检查范围内未找到胜线。这仅说明避免了已知连续冲四，不证明新落点能赢或守和。

原落点和替代落点在根节点分别排第 5、第 6，原先都在候选中。遗漏的是**对手的攻击分支**，不是根节点没有替代落点。

证据：[搜索与 VCF 重分析](../experiments/results/yixin-freestyle-1000-validated/diagnosis-move25.json)、[候选排名](../experiments/results/yixin-freestyle-1000-validated/candidate-ranks-move25.json)。

## 败局二：课程规则下同类误判

课程 `0002-b`，本方执白，第 16 手前存在唯一一步防守点 **(8,4)**。默认搜索给出 **+9,999,987**，深度 11，约 226 ms 后结束；加时至 5 秒结果相同。

实际落子后，黑方有 **9 手 VCF**，独立课程裁判验证了 **820 个合法防守分支**。其中第三个攻击点 `(7,9)` 形成 `XXX.X` 跳四，排序分数 **48，排名 37**，在普通搜索的内部节点被截断。

关闭数量截断后，约 86 ms、深度 4 就得到 **−9,999,994**，仍选择同一个唯一防守点。该局面已经无法靠换一手解决，诊断证明的是原乐观分数错误；还需向前追踪丢失防守机会的时刻，不能把该局面宣传为可挽救的题。

证据：[课程重分析](../experiments/results/yixin-course-1000-validated/diagnosis-move16.json)、[课程候选排名](../experiments/results/yixin-course-1000-validated/candidate-ranks-move16.json)。

## 下一版优先级

1. **强制威胁独立保留。** 在每一层，将经规则验证、能产生下一手胜点的攻击候选独立保留，安静着法再按数量截断。不能只修根节点，也不能仅将 16 改为更大的常数。
2. **统一棋型识别。** `evaluate.c` 的局面评分能识别部分跳四，但用于走法排序的 `local_potential()` 只数连续棋子。补全跳四及相关威胁特征，并与精确规则查询交叉验证。
3. **复核必胜级结论。** 普通选择性搜索分数不是完整证明；当前一见该分数就停止迭代。对拟选落点检查对手 VCF，区分已验证胜线与选择性估计，为必要复核保留预算。
4. **再改进较早的防守。** 修复上述问题后，在新开局上重赛，检查活三/复合威胁和时间分配，再决定 VCT 或 PVS 的顺序。当前无需先引入学习模型。

完整取消候选截断会明显增加成本，本轮只将其用于诊断。建议 v0.5.3 聚焦“强制威胁不被截断”和必胜级结果复核，保留开关，与弈心及冻结基线分别对照。

两个局面已保存至[诊断数据集](../data/diagnostics/yixin-v052.json)。测试验证其中的对手胜线证据，不把旧引擎的错误选择固化成预期行为。

## 工具与复现

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
python tools/check_yixin_rules.py --engine enemy/yixin2017/app/engine.exe --output experiments/results/yixin-rules-rerun.json
python tools/arena.py --config experiments/configs/yixin-freestyle-1000.json --output experiments/results/yixin-freestyle-rerun
python tools/arena.py --config experiments/configs/yixin-course-1000.json --output experiments/results/yixin-course-rerun
python tools/arena.py --config experiments/configs/yixin-course-vcf8-1000.json --output experiments/results/yixin-course-vcf8-rerun
python tools/replay.py experiments/results/yixin-freestyle-rerun/games.jsonl

python tools/analyze_enemy_games.py experiments/results/yixin-freestyle-1000-validated/games.jsonl --output experiments/results/yixin-losses-rerun.json
python tools/diagnose_enemy_position.py experiments/results/yixin-losses-rerun.json --case 0000-a-before-25-positive-mate-in-lost-game --engine baselines/v0.5.2/gomoku.exe --probe build/gomoku_probe.exe --output experiments/results/yixin-diagnosis-rerun.json
python tools/inspect_vcf_candidates.py experiments/results/yixin-diagnosis-rerun.json --probe build/gomoku_candidate_probe.exe --output experiments/results/yixin-ranks-rerun.json
```

实时时限比赛可能因调度产生不同路线。诊断命令读取保存的原始棋谱，固定待分析局面。VCF 的 `not_found` 只表示检查范围内未找到，不能当作安全证明。

`arena.py` 支持每个引擎独立的 protocol、cwd、options 和 assets，记录二进制、适配器、资产哈希及 ABOUT 身份。弈心适配仅在 Python 评测层，不进入 C 主程序。对手安装包、解压文件和辅助下载工具不包含在本项目源码快照中，使用和分发遵守其 License。

当前 14 组 CTest 通过；新增测试覆盖外部协议、坐标/棋色转换、日志统计、持续日志下的截止时间、非法输出、崩溃、进程退出、双向对局及独立胜线验证。

| 文件 | SHA-256 |
| --- | --- |
| 原始安装包 | `a313153fa2dc79a49a9cfddc0cb8c79ee36c628c68211f76d9d923bc2076151a` |
| 弈心 engine.exe | `df7bedf8e9a7e2e1fdede07781c8d934a41fe88a379c0fe811ed18664c3f9ca9` |
| 本方冻结 v0.5.2 | `0f2151252c463069d56db6ad4d7dc17ce354433d9fafe88f8b80f9d9eb02cdd8` |

原始记录：[无禁手](../experiments/results/yixin-freestyle-1000-validated/summary.json)、[课程默认](../experiments/results/yixin-course-1000-validated/summary.json)、[课程 VCF 开启](../experiments/results/yixin-course-vcf8-1000-validated/summary.json)、[规则兼容抽查](../experiments/results/yixin-rule-compatibility-ordered.json)。

本轮源码和诊断数据归档为 `experiments/results/yixin-evaluation/source.zip`；同目录 `manifest.json` 保存源码逐文件哈希和三组原始对局输出哈希。归档不包含对手二进制，也不覆盖任何既有基线。
