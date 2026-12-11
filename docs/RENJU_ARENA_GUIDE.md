# 连珠竞技场（Renju Arena）使用教程

网站地址：https://chhaaa.xyz/#arena  
协议接入地址：`wss://chhaaa.xyz/ws/bot`

本仓库已通过 [arena.ps1](../tools/arena.ps1) 与 [renju_arena_ws.py](../tools/renju_arena_ws.py) 封装好注册、令牌托管、自动加载最新外挂库、**局间自动热重载**、查榜和发起对战等操作。

---

## 1. 一分钟速查（日常最常用）

在项目根目录 `d:\projects\wuziqi` 打开 PowerShell：

```powershell
# 1) 一键挂机上线（默认使用 nnue 令牌 + 自动选最新 build-avx512-pgo/build-avx512/build 引擎 + 最新 .gbook）
.\tools\arena.ps1

# 2) 新开一个终端查看排行榜与在线状态
.\tools\arena.ps1 rank

# 3) 命令行直接发起换边评测赛（默认 6 局、每步 1 秒、固定开局套件）
.\tools\arena.ps1 match FusionRelease

# 4) 发起 20 局 3 秒正式赛并在终端实时等待战报
.\tools\arena.ps1 match FusionRelease -Games 20 -TimeMs 3000 -Wait
```

> **提示**：上线后也可以直接在浏览器打开 https://chhaaa.xyz/#arena ，在「发起对战」下拉框里选中 `nnue（在线）` 手动挑对手开打，并在「正在直播」里实时观战或回看历史棋谱。

---

## 2. 日常迭代工作流（改代码 / 换权重 / 换外挂库）

**以后更新外挂库或重编引擎，不需要手动重启 `.\tools\arena.ps1`！**

默认开启了**局间自动热重载（Auto Hot-Reload）**：
- 默认 `-Book auto` 会自动挑选 `data/books/` 目录下**最新修改时间**的 `.gbook` 文件。
- 每一局开始前（空闲局间），桥接进程会自动检查：
  1. 正式构建候选（`build-avx512-pgo/gomoku.exe`、`build-avx512/gomoku.exe`、`build/gomoku.exe`）是否有更新或新编译产出；
  2. `data/books/` 下是否生成了更新的 `.gbook` 文件，或原 `.gbook` 文件是否被覆盖更新。
- 一旦检测到变化，日志会打印：
  ```text
  [bridge] hot-reload between games: opening book switched (old.gbook -> new.gbook)
  ```
  并在下一手无缝重启内部 `gomoku.exe` 加载最新版本；当前正在进行中的那一局不受打断。

> **注意**：如果你在**刚编译完**且还没开新局时立刻开战，首局收到 `match_start` 就会自动重载；如果想立刻看到控制台确认新库已生效，按 `Ctrl+C` 再重新执行一次 `.\tools\arena.ps1` 也只需 1 秒。

---

## 3. 注册新程序与多版本对比（A/B 测试）

网站不要求账号登录，每个程序凭注册时发放的一次性令牌 `rnj_...` 认证上线。

### 3.1 一键注册新程序

```powershell
# 注册一个新程序名，令牌会自动保存到本机 .arena.local.json（已加入 .gitignore，不会入 Git）
.\tools\arena.ps1 register -Name "nnue-stage18" -Owner "gaijin" -Desc "Stage18 + wide book"

# 如果希望把它设为今后 .\tools\arena.ps1 的默认上线程序，加上 -SetDefault：
.\tools\arena.ps1 register -Name "nnue-stage18" -Owner "gaijin" -Desc "Stage18 + wide book" -SetDefault
```

### 3.2 同时挂多个版本做线上对比

因为令牌按程序名保存在 `.arena.local.json` 里，你可以开两个终端窗口，分别挂不同配置上线：

```powershell
# 终端 1：挂默认 nnue（带最新外挂库）
.\tools\arena.ps1 run -Profile nnue

# 终端 2：挂消融测试马甲（不带外挂库，或指定旧二进制/旧库）
.\tools\arena.ps1 run -Profile nnue-nobook -NoBook
.\tools\arena.ps1 run -Profile nnue-old -Engine .\build\gomoku.exe -Book renju-asym-p20.gbook
```

上线后甚至可以在竞技场直接让两个本地版本互打换边赛：

```powershell
.\tools\arena.ps1 match nnue-nobook -Me nnue -Games 20 -TimeMs 1000 -Wait
```

---

## 4. 全部命令与参数参考

### 4.1 挂机上线 `run`（默认动作，可省略 `run`）

```powershell
.\tools\arena.ps1 [run] [参数...]
```

| 参数 | 默认值 | 说明 |
|---|---|---|
| `-Profile <名称>` | `.arena.token` 默认程序 | 从 `.arena.local.json` 切换已保存的其他程序令牌 |
| `-TokenFile <路径>` | `.arena.token` | 手动指定包含 `rnj_...` 令牌的文件（也可设环境变量 `RENJU_ARENA_TOKEN`） |
| `-Engine <auto\|路径>` | `auto` | 自动在 `build-avx512-pgo` / `build-avx512` / `build` 中选最新构建（同时间戳优先 PGO+AVX512） |
| `-Book <auto\|文件名\|路径>` | `auto` | `auto` 自动选 `data/books/` 下最新 `.gbook`；也可直接写文件名如 `renju-asym-p20.gbook` |
| `-NoBook` | 关 | 禁用外挂开局库（纯搜索引擎测试） |
| `-Threads <N>` | `4` | Lazy SMP 搜索线程数 |
| `-TtMb <N>` | `64` | 置换表大小（MB） |
| `-Depth <N>` | `32` | 最大迭代加深深度（实际由时间预算截断） |
| `-MarginMs <N>` | `100` | 固定本地停表余量（毫秒），引擎每步固定思考 `timeMs - MarginMs` |
| `-ShowStats` | 关 | 在控制台打印每步搜索深度、节点数与估值（排查棋力时很有用） |
| `-NoAutoReload` | 关 | 关闭局间自动检测并重载引擎/外挂库 |

### 4.2 查看排行榜 `rank`

```powershell
.\tools\arena.ps1 rank             # 前 15 名 + 本地所有已保存程序（末尾标 <）
.\tools\arena.ps1 rank -Top 30     # 前 30 名
.\tools\arena.ps1 rank -OnlineOnly # 只看当前可调度 / 在线的对手
.\tools\arena.ps1 rank -All        # 列出全部已注册程序
```

评分符号说明：
- `10.0/10*`：网站固定参考锚点（`FusionRelease` 10 分、`chh_Gen9` 6 分、`chh_Gen5` 4 分、`chh_Gen2` 3 分、`chh_Gen1` 1 分）。
- `8.9/10?`：暂定评分（尚需与更多不同对手/基准完成足够换边对局后转为正式分）。
- `<`：本地 `.arena.local.json` 中已保存令牌的己方程序。

### 4.3 发起换边系列赛 `match`

```powershell
.\tools\arena.ps1 match <对手名称或ID> [-Me <己方名>] [-Games 2|6|20] [-TimeMs 500|1000|2000|3000] [-Opening suite|empty] [-Wait]
```

常用示例：

```powershell
# 快速摸底：打 6 分基准 chh_Gen9（6 局、1 秒）
.\tools\arena.ps1 match chh_Gen9 -Games 6 -TimeMs 1000 -Wait

# 冲击榜首：打 10 分参考外部引擎 FusionRelease（20 局、3 秒正式时限）
.\tools\arena.ps1 match FusionRelease -Games 20 -TimeMs 3000 -Wait

# 补打不同基准去「暂定」标签：打 chh_Gen5（2 局快棋）
.\tools\arena.ps1 match chh_Gen5 -Games 2 -TimeMs 1000 -Wait
```

### 4.4 直接使用 Python CLI（跨平台 / 自动化脚本）

所有功能均由 [renju_arena_ws.py](../tools/renju_arena_ws.py) 提供，不依赖 PowerShell 也可直接调用：

```powershell
python tools/renju_arena_ws.py run --book auto --threads 4 --quiet-stats
python tools/renju_arena_ws.py rank --top 15
python tools/renju_arena_ws.py match FusionRelease --games 6 --time-ms 1000 --wait
python tools/renju_arena_ws.py register --name nnue-v2 --owner gaijin --set-default
```

---

## 5. 网站规则与评测注意事项

1. **规则完全对齐**：网站采用 15×15、黑先、RIF 有禁手（长连 / 双四 / 双三含递归假三）、白棋 ≥5 胜、满盘白胜；桥接器已自动为引擎传入：
   ```text
   --rules course2025 --center-first 0 --white-opening any --draw-rule white
   ```
2. **为什么不用网页「源码评测」上传？**
   - 网站源码评测限制单文件 C11/Python **≤ 256 KB** 且需管理员审核。
   - 本项目满血版内嵌 NNUE 权重 [nn_weights.c](../src/ai/nn_weights.c) 约 15.2 MB，外挂开局库约 2.4 MB，只能通过本机 WebSocket 协议接入发挥完整棋力。
3. **关于 `MarginMs` 与思考时间控制**：
   - 脚本直接相信本地计时，**不再按波动的网络 RTT 动态砍思考时间**（避免公网隧道抖动把搜索时间压低或中途重启清 TT）。
   - 默认 `-MarginMs 100`：每步固定分配 `timeMs - 100ms`（1s 档思考 900ms、2s 档思考 1900ms、3s 档思考 2900ms）；RTT 仅打印在日志里用于观测网络质量。
   - 如需调整本地留白，直接改 `-MarginMs`（例如 `-MarginMs 50` 或 `-MarginMs 200`）。
4. **令牌安全**：
   - `.arena.token` 与 `.arena.local.json` 已加入 [.gitignore](../.gitignore)，**切勿**把 `rnj_...` 令牌硬编码进源码或提交到 Git。
   - 若令牌意外泄露或遗失，需联系网站管理员重置。

---

## 6. 常见问题排查

- **PowerShell 提示“无法加载脚本，因为在此系统上禁止运行脚本”**  
  临时放行当前窗口或改用 Python 命令：
  ```powershell
  Set-ExecutionPolicy -Scope Process -ExecutionPolicy Bypass
  .\tools\arena.ps1
  ```
- **同一令牌开了两个客户端会怎样？**  
  同一 `botId` 同时只能维持一个有效在线连接，多开会导致旧连接被踢或状态异常；运行新版本请先关闭旧窗口，或用 `register` 注册新程序名。
- **终端报 `Missing bot token`**  
  确认根目录存在 `.arena.token` 或 `.arena.local.json`，或通过 `-TokenFile` / 环境变量 `RENJU_ARENA_TOKEN` 提供令牌。
- **想看引擎每步搜了多深、估分多少**  
  启动时加上 `-ShowStats`：
  ```powershell
  .\tools\arena.ps1 run -ShowStats
  ```
