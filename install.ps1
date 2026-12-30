<#
.SYNOPSIS
    安装 Steam-NonSteam-Notify（Steam 非 Steam 游戏游玩弹窗修复工具，wsock32.dll 伴生代理）到 Steam 目录。
.DESCRIPTION
    在不修改 Steam 本体及 OpenSteamTool / Fluent-Steam-Lua 文件的前提下，
    仅向 Steam 根目录写入 wsock32.dll，自动清理旧版 psapi.dll 与已解锁的 .old 备份。
.PARAMETER SteamPath
    手动指定 Steam 安装目录（留空则自动从注册表识别）。
.PARAMETER NonInteractive
    非交互模式：找不到路径时不弹出输入提示，直接报错退出。
#>
param(
    [string]$SteamPath = "",
    [switch]$NonInteractive
)

$ErrorActionPreference = "Stop"

function Resolve-SteamDirectory {
    param(
        [string]$ExplicitPath,
        [switch]$NoPrompt
    )

    if (-not [string]::IsNullOrWhiteSpace($ExplicitPath)) {
        return $ExplicitPath.Trim().Trim('"')
    }

    # 优先读取当前用户注册表
    try {
        $hkcu = (Get-ItemProperty -Path "HKCU:\Software\Valve\Steam" -Name "SteamPath" -ErrorAction Stop).SteamPath
        if (-not [string]::IsNullOrWhiteSpace($hkcu)) {
            return $hkcu.Trim()
        }
    } catch { }

    # 回退读取系统安装路径
    try {
        $hklm = (Get-ItemProperty -Path "HKLM:\SOFTWARE\WOW6432Node\Valve\Steam" -Name "InstallPath" -ErrorAction Stop).InstallPath
        if (-not [string]::IsNullOrWhiteSpace($hklm)) {
            return $hklm.Trim()
        }
    } catch { }

    if (-not $NoPrompt) {
        $inputPath = Read-Host "未自动检测到 Steam 安装目录，请手动输入路径（例如 C:\Program Files (x86)\Steam）"
        if (-not [string]::IsNullOrWhiteSpace($inputPath)) {
            return $inputPath.Trim().Trim('"')
        }
    }

    throw "未能识别有效的 Steam 安装目录，请使用 -SteamPath 参数手动指定。"
}

Write-Host "==================================================" -ForegroundColor Cyan
Write-Host "  Steam-NonSteam-Notify 安装程序 (wsock32.dll 伴生代理)" -ForegroundColor Cyan
Write-Host "==================================================" -ForegroundColor Cyan
Write-Host ""

# [1/4] 识别 Steam 安装目录与运行状态
Write-Host "[1/4] 正在检测 Steam 安装目录..." -ForegroundColor Yellow
$resolvedSteam = Resolve-SteamDirectory -ExplicitPath $SteamPath -NoPrompt:$NonInteractive
if (-not (Test-Path -LiteralPath $resolvedSteam -PathType Container)) {
    throw "Steam 目录不存在：$resolvedSteam"
}

$steamExe = Join-Path $resolvedSteam "steam.exe"
if (-not (Test-Path -LiteralPath $steamExe -PathType Leaf)) {
    throw "未在目标目录找到 steam.exe，请确认路径是否正确：$resolvedSteam"
}

$steamRunning = $false
try {
    $procs = Get-Process -Name "steam" -ErrorAction SilentlyContinue
    if ($procs) {
        $steamRunning = $true
    }
} catch { }

Write-Host "      Steam 目录：$resolvedSteam"
if ($steamRunning) {
    Write-Host "      运行状态：Steam 正在运行（安装时将自动处理文件占用，重启后生效）" -ForegroundColor DarkYellow
} else {
    Write-Host "      运行状态：Steam 未运行（安装后直接启动即可生效）" -ForegroundColor Green
}

# [2/4] 定位并校验源 DLL
Write-Host ""
Write-Host "[2/4] 正在校验待安装的 wsock32.dll..." -ForegroundColor Yellow
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$candidates = @(
    (Join-Path $scriptDir "dist\wsock32.dll"),
    (Join-Path $scriptDir "wsock32.dll")
)

$srcDll = $null
foreach ($cand in $candidates) {
    if (Test-Path -LiteralPath $cand -PathType Leaf) {
        $srcDll = $cand
        break
    }
}

if (-not $srcDll) {
    throw "未找到待安装的 wsock32.dll（已检查 dist\wsock32.dll 与脚本同级目录）。请先运行 build.ps1 完成构建。"
}

$srcItem = Get-Item -LiteralPath $srcDll
$srcHash = (Get-FileHash -LiteralPath $srcDll -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host "      源文件路径：$srcDll"
Write-Host "      文件大小：$($srcItem.Length) 字节 ($([Math]::Round($srcItem.Length / 1KB, 1)) KB)"
Write-Host "      SHA-256 ：$srcHash"

# [3/4] 清理残留备份并安装 wsock32.dll
Write-Host ""
Write-Host "[3/4] 正在清理旧文件并写入 wsock32.dll..." -ForegroundColor Yellow
$dstDll = Join-Path $resolvedSteam "wsock32.dll"
$needRestart = $steamRunning

# 尝试清理此前留下的 wsock32.dll.old* 备份
Get-ChildItem -LiteralPath $resolvedSteam -Filter "wsock32.dll.old*" -ErrorAction SilentlyContinue | ForEach-Object {
    try {
        Remove-Item -LiteralPath $_.FullName -Force -ErrorAction Stop
        Write-Host "      已清理旧备份：$($_.Name)"
    } catch {
        Write-Host "      旧备份仍被占用，暂跳过：$($_.Name)" -ForegroundColor DarkGray
    }
}

# 尝试清理早期方案残留的 psapi.dll
$stalePsapi = Join-Path $resolvedSteam "psapi.dll"
if (Test-Path -LiteralPath $stalePsapi -PathType Leaf) {
    try {
        Remove-Item -LiteralPath $stalePsapi -Force -ErrorAction Stop
        Write-Host "      已清理旧版残留：psapi.dll"
    } catch {
        Write-Host "      旧版 psapi.dll 暂无法删除（可能被占用）：$($_.Exception.Message)" -ForegroundColor DarkYellow
    }
}

$renamedLocked = $false
try {
    Copy-Item -LiteralPath $srcDll -Destination $dstDll -Force -ErrorAction Stop
} catch {
    # Steam 运行时会锁定已加载的 wsock32.dll，但 Windows 允许重命名已映射的 DLL，
    # 这样即可把新版放到 wsock32.dll 位置，等待下次重启 Steam 生效。
    if (Test-Path -LiteralPath $dstDll -PathType Leaf) {
        $backupPath = Join-Path $resolvedSteam "wsock32.dll.old"
        if (Test-Path -LiteralPath $backupPath -PathType Leaf) {
            try {
                Remove-Item -LiteralPath $backupPath -Force -ErrorAction Stop
            } catch {
                $stamp = Get-Date -Format "yyyyMMddHHmmss"
                $backupPath = Join-Path $resolvedSteam "wsock32.dll.old.$stamp"
            }
        }
        Move-Item -LiteralPath $dstDll -Destination $backupPath -Force -ErrorAction Stop
        Write-Host "      检测到旧版 wsock32.dll 正被占用，已重命名为：$(Split-Path -Leaf $backupPath)" -ForegroundColor DarkYellow
        Copy-Item -LiteralPath $srcDll -Destination $dstDll -Force -ErrorAction Stop
        $renamedLocked = $true
        $needRestart = $true
    } else {
        throw
    }
}

# [4/4] 校验安装结果
Write-Host ""
Write-Host "[4/4] 正在校验安装结果..." -ForegroundColor Yellow
if (-not (Test-Path -LiteralPath $dstDll -PathType Leaf)) {
    throw "安装校验失败：未在目标目录找到 $dstDll"
}

$dstHash = (Get-FileHash -LiteralPath $dstDll -Algorithm SHA256).Hash.ToLowerInvariant()
if ($dstHash -ne $srcHash) {
    throw "安装校验失败：目标文件 SHA-256 与源文件不一致！`n源：$srcHash`n目标：$dstHash"
}

$logPath = Join-Path $resolvedSteam "spacewar_broadcast.log"
$iniPath = Join-Path $resolvedSteam "spacewar_broadcast.ini"

Write-Host ""
Write-Host "==================================================" -ForegroundColor Green
Write-Host "  安装成功！SHA-256 校验通过" -ForegroundColor Green
Write-Host "==================================================" -ForegroundColor Green
Write-Host "目标文件：$dstDll"
Write-Host "运行日志：$logPath（每次启动 Steam 自动清空重写）"
Write-Host "可选配置：$iniPath（支持 enabled=1、target_appid=480 热重载）"
Write-Host "安全确认：未修改 dwmapi.dll / xinput1_4.dll / OpenSteamTool.dll / opensteamtool.toml，也未强制结束 Steam。"
Write-Host ""
if ($renamedLocked -or $needRestart) {
    Write-Host "下一步：请完全退出并重新启动 Steam，新版 wsock32.dll 即可生效。" -ForegroundColor Cyan
} else {
    Write-Host "下一步：直接启动 Steam 即可生效；启动游戏后可在 spacewar_broadcast.log 查看改写记录。" -ForegroundColor Cyan
}
