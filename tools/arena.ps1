<#
.SYNOPSIS
    连珠竞技场 (https://chhaaa.xyz) 一键操作脚本（兼容 Windows PowerShell 5.1）。

.EXAMPLE
    .\tools\arena.ps1
    直接挂机上线（自动加载最新 gomoku.exe、最新 .gbook 外挂库，并在局间自动热重载）。

.EXAMPLE
    .\tools\arena.ps1 rank
    查看当前排行榜前 15 名及本地程序状态。

.EXAMPLE
    .\tools\arena.ps1 match FusionRelease -Games 6 -TimeMs 1000 -Wait
    发起 6 局换边赛（每步 1 秒）并在终端跟踪赛果。

.EXAMPLE
    .\tools\arena.ps1 register -Name "nnue-v2" -Owner "gaijin" -Desc "New weights" -SetDefault
    一键注册新程序并自动保存令牌到本机未跟踪文件。
#>

[CmdletBinding()]
param(
    [Parameter(Position = 0)]
    [ValidateSet("run", "rank", "match", "register", "help")]
    [string]$Action = "run",

    [Parameter(Position = 1)]
    [string]$Target = "",

    # Common / run options
    [string]$Profile = "",
    [string]$TokenFile = "",
    [string]$Engine = "",
    [string]$Book = "auto",
    [switch]$NoBook,
    [int]$Threads = 4,
    [int]$TtMb = 64,
    [int]$Depth = 32,
    [int]$MarginMs = 100,
    [switch]$ShowStats,
    [switch]$NoAutoReload,

    # rank options
    [int]$Top = 15,
    [switch]$All,
    [switch]$OnlineOnly,

    # match options
    [string]$Me = "",
    [ValidateSet(2, 6, 20)]
    [int]$Games = 6,
    [ValidateSet(500, 1000, 2000, 3000)]
    [int]$TimeMs = 1000,
    [ValidateSet("suite", "empty")]
    [string]$Opening = "suite",
    [switch]$Wait,

    # register options
    [string]$Name = "",
    [string]$Owner = "gaijin",
    [string]$Desc = "",
    [switch]$SetDefault,
    [switch]$ShowToken
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$PyScript = Join-Path $PSScriptRoot "renju_arena_ws.py"

if ($Action -eq "help") {
    Write-Host @"
连珠竞技场一键工具 (.\tools\arena.ps1)

常用命令:
  .\tools\arena.ps1                                          # 一键上线（自动最新引擎+最新.gbook+热重载）
  .\tools\arena.ps1 run -NoBook                              # 上线但禁用外挂库（做消融测试）
  .\tools\arena.ps1 run -Book renju-asym-p20.gbook           # 指定某一版外挂库上线
  .\tools\arena.ps1 run -Profile nnue-v2                     # 切换另一个已注册的程序令牌上线
  .\tools\arena.ps1 rank                                     # 查看排行榜前 15 名
  .\tools\arena.ps1 rank -All                                # 查看全部 56+ 程序
  .\tools\arena.ps1 match FusionRelease                      # 发起 6 局 1s 固定开局换边赛
  .\tools\arena.ps1 match FusionRelease -Games 20 -TimeMs 3000 -Wait
                                                             # 发起 20 局 3s 正式赛并等待输出战报
  .\tools\arena.ps1 register -Name "nnue-v2" -Owner "gaijin" -SetDefault
                                                             # 注册新程序并自动保存令牌（不入 Git）

详细说明见 docs/RENJU_ARENA_GUIDE.md
"@
    exit 0
}

$pyArgs = @($PyScript, $Action)

switch ($Action) {
    "run" {
        if ($Profile) { $pyArgs += @("--profile", $Profile) }
        if ($TokenFile) { $pyArgs += @("--token-file", $TokenFile) }
        if ($Engine) { $pyArgs += @("--engine", $Engine) }
        if ($NoBook) {
            $pyArgs += "--no-book"
        } elseif ($Book) {
            $pyArgs += @("--book", $Book)
        }
        $pyArgs += @("--threads", "$Threads", "--tt-mb", "$TtMb", "--depth", "$Depth", "--margin-ms", "$MarginMs")
        if (-not $ShowStats) { $pyArgs += "--quiet-stats" }
        if ($NoAutoReload) { $pyArgs += "--no-auto-reload" }
    }
    "rank" {
        $pyArgs += @("--top", "$Top")
        if ($All) { $pyArgs += "--all" }
        if ($OnlineOnly) { $pyArgs += "--online" }
    }
    "match" {
        if (-not $Target) {
            Write-Error "请指定对手名称，例如：.\tools\arena.ps1 match FusionRelease"
            exit 2
        }
        $pyArgs += @($Target, "--games", "$Games", "--time-ms", "$TimeMs", "--opening", $Opening)
        if ($Me) { $pyArgs += @("--me", $Me) }
        if ($Wait) { $pyArgs += "--wait" }
    }
    "register" {
        $regName = if ($Name) { $Name } else { $Target }
        if (-not $regName) {
            Write-Error "请指定程序名称，例如：.\tools\arena.ps1 register -Name `"nnue-v2`" -Owner `"gaijin`""
            exit 2
        }
        $pyArgs += @("--name", $regName, "--owner", $Owner, "--desc", $Desc)
        if ($SetDefault) { $pyArgs += "--set-default" }
        if ($ShowToken) { $pyArgs += "--show-token" }
    }
}

Push-Location $RepoRoot
try {
    & python @pyArgs
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
