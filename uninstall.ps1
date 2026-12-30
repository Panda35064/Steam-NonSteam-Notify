<#
.SYNOPSIS
    从 Steam 目录卸载 Steam-NonSteam-Notify（Steam 非 Steam 游戏游玩弹窗修复工具，wsock32.dll 伴生代理）。
.DESCRIPTION
    仅移除 wsock32.dll、wsock32.dll.old*、旧版 psapi.dll 及 spacewar_broadcast.log；
    不会触碰 OpenSteamTool / Fluent-Steam-Lua 相关文件。
.PARAMETER SteamPath
    手动指定 Steam 安装目录（留空则自动从注册表识别）。
.PARAMETER RemoveConfig
    同时删除可选配置文件 spacewar_broadcast.ini。
.PARAMETER NonInteractive
    非交互模式：不弹出确认提示。
#>
param(
    [string]$SteamPath = "",
    [switch]$RemoveConfig,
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

    try {
        $hkcu = (Get-ItemProperty -Path "HKCU:\Software\Valve\Steam" -Name "SteamPath" -ErrorAction Stop).SteamPath
        if (-not [string]::IsNullOrWhiteSpace($hkcu)) {
            return $hkcu.Trim()
        }
    } catch { }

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
Write-Host "  Steam-NonSteam-Notify 卸载程序 (wsock32.dll 伴生代理)" -ForegroundColor Cyan
Write-Host "==================================================" -ForegroundColor Cyan
Write-Host ""

# [1/3] 识别 Steam 目录
Write-Host "[1/3] 正在检测 Steam 安装目录..." -ForegroundColor Yellow
$resolvedSteam = Resolve-SteamDirectory -ExplicitPath $SteamPath -NoPrompt:$NonInteractive
if (-not (Test-Path -LiteralPath $resolvedSteam -PathType Container)) {
    throw "Steam 目录不存在：$resolvedSteam"
}
Write-Host "      Steam 目录：$resolvedSteam"

# [2/3] 移除代理 DLL、残留备份与日志
Write-Host ""
Write-Host "[2/3] 正在移除伴生代理与相关残留..." -ForegroundColor Yellow
$lockedWarning = $false

$wsockDst = Join-Path $resolvedSteam "wsock32.dll"
if (Test-Path -LiteralPath $wsockDst -PathType Leaf) {
    try {
        Remove-Item -LiteralPath $wsockDst -Force -ErrorAction Stop
        Write-Host "      已删除：$wsockDst"
    } catch {
        # Steam 运行时无法直接删除已加载的 DLL，改为重命名以便下次启动不再加载
        $backupPath = Join-Path $resolvedSteam "wsock32.dll.old"
        if (Test-Path -LiteralPath $backupPath -PathType Leaf) {
            try {
                Remove-Item -LiteralPath $backupPath -Force -ErrorAction Stop
            } catch {
                $stamp = Get-Date -Format "yyyyMMddHHmmss"
                $backupPath = Join-Path $resolvedSteam "wsock32.dll.old.$stamp"
            }
        }
        try {
            Move-Item -LiteralPath $wsockDst -Destination $backupPath -Force -ErrorAction Stop
            Write-Host "      wsock32.dll 正被运行中的 Steam 占用，已重命名为：$(Split-Path -Leaf $backupPath)" -ForegroundColor DarkYellow
            Write-Host "      （下次重启 Steam 后不再加载，届时可再次运行本脚本清理该备份文件）" -ForegroundColor DarkYellow
            $lockedWarning = $true
        } catch {
            Write-Host "      删除或重命名 wsock32.dll 失败：$($_.Exception.Message)" -ForegroundColor Red
            throw
        }
    }
} else {
    Write-Host "      不存在，跳过：wsock32.dll" -ForegroundColor DarkGray
}

foreach ($name in @("psapi.dll", "spacewar_broadcast.log")) {
    $target = Join-Path $resolvedSteam $name
    if (Test-Path -LiteralPath $target -PathType Leaf) {
        try {
            Remove-Item -LiteralPath $target -Force -ErrorAction Stop
            Write-Host "      已删除：$target"
        } catch {
            Write-Host "      无法删除（可能被占用）：$name" -ForegroundColor DarkYellow
            $lockedWarning = $true
        }
    } else {
        Write-Host "      不存在，跳过：$name" -ForegroundColor DarkGray
    }
}

Get-ChildItem -LiteralPath $resolvedSteam -Filter "wsock32.dll.old*" -ErrorAction SilentlyContinue | ForEach-Object {
    try {
        Remove-Item -LiteralPath $_.FullName -Force -ErrorAction Stop
        Write-Host "      已删除旧备份：$($_.Name)"
    } catch {
        Write-Host "      旧备份仍被占用，暂跳过：$($_.Name)" -ForegroundColor DarkYellow
        $lockedWarning = $true
    }
}

# [3/3] 处理可选配置文件
Write-Host ""
Write-Host "[3/3] 正在检查可选配置文件..." -ForegroundColor Yellow
$iniPath = Join-Path $resolvedSteam "spacewar_broadcast.ini"
if (Test-Path -LiteralPath $iniPath -PathType Leaf) {
    $shouldDeleteIni = [bool]$RemoveConfig
    if (-not $shouldDeleteIni -and -not $NonInteractive) {
        $answer = Read-Host "      检测到配置文件 spacewar_broadcast.ini，是否一并删除？[y/N]"
        if ($answer -match "^(y|yes)$") {
            $shouldDeleteIni = $true
        }
    }
    if ($shouldDeleteIni) {
        Remove-Item -LiteralPath $iniPath -Force
        Write-Host "      已删除：$iniPath"
    } else {
        Write-Host "      已保留配置文件：$iniPath（如需删除可加上 -RemoveConfig 参数）"
    }
} else {
    Write-Host "      不存在配置文件 spacewar_broadcast.ini，跳过。" -ForegroundColor DarkGray
}

Write-Host ""
Write-Host "==================================================" -ForegroundColor Green
Write-Host "  卸载流程完成" -ForegroundColor Green
Write-Host "==================================================" -ForegroundColor Green
Write-Host "安全确认：未修改 dwmapi.dll / xinput1_4.dll / OpenSteamTool.dll / opensteamtool.toml。"
if ($lockedWarning) {
    Write-Host "提示：请完全退出并重启 Steam，随后可再次运行本卸载脚本以彻底清除残留的 .old 备份。" -ForegroundColor Cyan
}
