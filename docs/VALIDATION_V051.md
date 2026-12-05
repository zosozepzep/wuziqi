# v0.5.1 课程规则、独立裁判与 VCF 验证

平台：Windows x64、GCC 15.2 / MinGW、C99、Release。仍为非学习版本，没有训练、模型或开局库。当前可执行文件 SHA-256 为 `326be7da3e4af1e762ed5404448c3c996641c84b1ebea77f9d56ca50f403447f`。

## 交付与默认配置

- 独立 Python 禁手裁判：模拟后续落子并检查连续棋子集合；不调用 C 引擎，也不复用 C 的窗口/位掩码实现。
- arena、replay、开局生成器和分析 probe 支持 course2025，保存并核对规则版本、首手约束和判负原因，保留旧棋谱兼容性。
- VCF 支持课程规则，检查禁手攻击和防守，不会在获胜主线中放入非法黑棋。通过独立裁判验证全部合法防守。
- **课程 CLI 默认关闭 VCF**，用 `--vcf-depth 8` 显式启用。短时限开发对照没有显示收益，因此保留已验证功能，但不把功能增加等同于棋力提升。其他规则的默认值维持原样。

## 正确性

十一组 CTest 全部通过：core_and_ai、advanced_search、course_rules、course_terminal、arena_and_records、protocol_integration、tactical_fixtures，以及新增 course_tools、course_rule_differential、course_tactics、course_vcf_proofs。严格编译与 GCC 静态分析 `-fanalyzer -Wconversion -Werror` 通过；没有运行 ASan/UBSan。

独立规则交叉检查共 **26,729 次，全部一致**：21 个固定图例的八种对称变换（168 次）、20,000 个有固定种子的随机局面，以及 6,561 个局部横线组合。横线组合穷举九点线中除待落中心外八点的空/黑/白状态，并加上交叉方向的黑三；这不是全棋盘穷举。结果包括 2,088 次长连、2,467 次双四、306 次双三和 21,868 次非禁手。

C 和 Python 各自满足固定题目的预期，再进行彼此比较。两套实现仍共享同一份历史规则解释；这些结果不能证明覆盖所有正式连珠条款。原始数据：[course-rules-full.json](../experiments/results/course-rules-full.json)，包含随机种子及 C probe / Python 裁判校验值。

十个课程战术题全部通过，包含黑棋五连优先、白棋长连、禁手防守、旧棋形不作为当前禁手、黑棋连续冲四、白棋利用禁手点取胜。两条代表性 VCF：

| 攻击方与线路 | 独立验证 |
| --- | --- |
| 黑：H8 → 白 J8 → 黑 H9 → 白 H5 → 黑 H10 | 两个防守节点共枚举 426 个合法防守，其他防守均留下立即胜点 |
| 白：G7 → 黑 A1 → 白 H8 | H8 是黑棋禁点，A1 只是合法防守的代表；枚举 215 个合法防守，均挡不住白棋下一手获胜 |

这两类局面的八种旋转/镜像均通过完整防守检查。校验器还用篡改主线、可逃脱防守、对手成五反击和非法防守验证拒绝行为。深度或节点不足时，C VCF 返回 unknown 并清空线路，输入棋盘不被修改。战术记录：[course-tactics-vcf.json](../experiments/results/course-tactics-vcf.json)。

## 固定深度性能

同一个分析程序，关闭 VCF，深度上限 4，每组重复 3 次。所有开关组合的分数一致。单位为毫秒，中位数：

| 局面 | 完整重算 | 加 TT | 再加增量状态 | 再加排序 |
| --- | ---: | ---: | ---: | ---: |
| course_quiet | 836 | 672 | 642 | 546 |
| course_middle | 490 | 443 | 427 | 287 |

课程规则没有开启局部一步胜点缓存，仍要走通用规则查询；不能直接套用无禁手版本的增量收益。这里只覆盖两个局面，不能推断普遍速度或胜率。原始数据：[course-performance.json](../experiments/results/course-performance.json)。

## 100 ms VCF 开关对照

使用最终同一二进制，A 显式开启 VCF，B 关闭；8 个开发开局交换黑白，共 16 局。每步 100 ms、深度上限 12、不限节点，外层硬超时 500 ms，白棋首手区域 any。由独立 Python 裁判逐手判定，并完成 16 局完整回放校验。

结果为 **VCF 开启方 6 胜 10 负，得分率 37.5%**。按开局分组的 bootstrap 95% 区间为 18.75%–50%（8 组、10,000 次重采样、种子 1729）。执黑、执白各 3/8。

16 局均正常结束，没有禁手、非法落子、超时、协议错误或截断。实际响应时间：

| 配置 | 中位数 | P95 | 最大值 | 峰值 RSS |
| --- | ---: | ---: | ---: | ---: |
| VCF 开 | 99.462 ms | 100.032 ms | 100.472 ms | 5,853,184 bytes |
| VCF 关 | 99.506 ms | 100.029 ms | 100.296 ms | 5,865,472 bytes |

样本很小且来自开发集，不能断言 VCF 在所有预算下更差；但它没有提供默认开启能增强整体棋力的证据。VCF 会消耗部分普通搜索预算，所以课程模式暂时保持默认关闭。后续应先优化算杀的无效规则查询，再用新开局、更多对手和不同时间预算确认效果。

初次开发运行也得到 6 胜 10 负；最终运行是在调整 CLI 默认值后显式开启/关闭 VCF 的复核。两次使用相同开局，不能当作 32 个独立样本。报告采用最终 16 局数据。

原始记录：[summary.json](../experiments/results/course-vcf-final-v051/summary.json)、[config.json](../experiments/results/course-vcf-final-v051/config.json)、[games.jsonl](../experiments/results/course-vcf-final-v051/games.jsonl)、[moves.csv](../experiments/results/course-vcf-final-v051/moves.csv)。复现命令见 [评测说明](EVALUATION.md)。

## 兼容性与边界

原有 200 局 v0.4 历史棋谱使用新回放工具全部通过。课程新记录要求 rules_version、rules_options 和 board_reason，禁止把配置变更、禁手或人为截断伪装成正常训练数据。

VCF 仍只解决连续冲四，不是完整博弈求解。对方完全无合法着法时，当前 PV 格式不表示这种终局，VCF 保守返回 unknown，由普通搜索的规则回调判断。时间限制仍为协作式，输出、调度及一次规则查询可能跨过检查点。

今年正式规则未确定；白棋首手区域和人工追认条款仍见 [课程参考说明](COURSE_REFERENCE.md)。未与其他学生程序实战，不能把本次开发对照当作课程比赛成绩。
