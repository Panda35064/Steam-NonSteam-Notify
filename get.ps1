# Steam-NonSteam-Notify Online Installer / Manager
# Usage (PowerShell):
#   irm https://raw.githubusercontent.com/Panda35064/Steam-NonSteam-Notify/main/get.ps1 | iex
# Mirror (gh-proxy.com):
#   irm https://gh-proxy.com/https://raw.githubusercontent.com/Panda35064/Steam-NonSteam-Notify/main/get.ps1 | iex

& {
    $ErrorActionPreference = "Stop"

    # Enable TLS 1.2 / 1.3 on Windows PowerShell 5.1
    try {
        [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
        try {
            [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor 3072
        } catch { }
    } catch { }

    $Repo = "Panda35064/Steam-NonSteam-Notify"
    $DirectBase = "https://github.com/$Repo/releases/latest/download"
    $MirrorBase = "https://gh-proxy.com/https://github.com/$Repo/releases/latest/download"

    if ($env:SNS480_MIRROR -eq "gh-proxy") {
        $BaseUrls = @($MirrorBase, $DirectBase)
    } else {
        $BaseUrls = @($DirectBase, $MirrorBase)
    }

    function Resolve-SteamDir {
        param([switch]$NoPrompt)

        if (-not [string]::IsNullOrWhiteSpace($env:SNS480_STEAM_PATH)) {
            $explicit = $env:SNS480_STEAM_PATH.Trim().Trim('"')
            if (Test-Path -LiteralPath $explicit -PathType Container) {
                return $explicit
            }
            throw "SNS480_STEAM_PATH 指向的目录不存在：$explicit"
        }

        try {
            $hkcu = (Get-ItemProperty -Path "HKCU:\Software\Valve\Steam" -Name "SteamPath" -ErrorAction Stop).SteamPath
            if (-not [string]::IsNullOrWhiteSpace($hkcu) -and (Test-Path -LiteralPath $hkcu -PathType Container)) {
                return $hkcu.Trim()
            }
        } catch { }

        try {
            $hklm = (Get-ItemProperty -Path "HKLM:\SOFTWARE\WOW6432Node\Valve\Steam" -Name "InstallPath" -ErrorAction Stop).InstallPath
            if (-not [string]::IsNullOrWhiteSpace($hklm) -and (Test-Path -LiteralPath $hklm -PathType Container)) {
                return $hklm.Trim()
            }
        } catch { }

        if (-not $NoPrompt) {
            $inputPath = Read-Host "未自动检测到 Steam 安装目录，请手动输入路径（例如 C:\Program Files (x86)\Steam）"
            if (-not [string]::IsNullOrWhiteSpace($inputPath)) {
                return $inputPath.Trim().Trim('"')
            }
        }

        throw "未能识别有效的 Steam 安装目录。"
    }

    function Invoke-DownloadWithFallback {
        param(
            [Parameter(Mandatory = $true)][string]$FileName,
            [Parameter(Mandatory = $true)][string]$OutFile
        )

        $lastError = $null
        foreach ($base in $BaseUrls) {
            $url = "$base/$FileName"
            Write-Host "      正在下载：$url"
            try {
                Invoke-WebRequest -Uri $url -OutFile $OutFile -UseBasicParsing -TimeoutSec 30 -ErrorAction Stop
                if (Test-Path -LiteralPath $OutFile -PathType Leaf) {
                    $size = (Get-Item -LiteralPath $OutFile).Length
                    if ($size -gt 0) {
                        return $url
                    }
                }
                throw "下载的文件为空：$FileName"
            } catch {
                $lastError = $_
                Write-Host "      下载失败，尝试备用源... ($($_.Exception.Message))" -ForegroundColor DarkYellow
            }
        }
        throw "所有下载源均失败（$FileName）：$($lastError.Exception.Message)"
    }

    function Get-ExpectedSha256 {
        param(
            [Parameter(Mandatory = $true)][string]$SumsPath,
            [Parameter(Mandatory = $true)][string]$TargetFileName
        )

        $lines = Get-Content -LiteralPath $SumsPath -ErrorAction Stop
        foreach ($line in $lines) {
            $trimmed = $line.Trim()
            if ([string]::IsNullOrWhiteSpace($trimmed)) { continue }
            if ($trimmed -match "^([0-9a-fA-F]{64})\s+\*?(.+)$") {
                $hash = $Matches[1].ToLowerInvariant()
                $name = $Matches[2].Trim()
                if ($name -ieq $TargetFileName) {
                    return $hash
                }
            }
        }
        throw "SHA256SUMS.txt 中未找到 $TargetFileName 的校验值。"
    }

    function Invoke-Install {
        param([switch]$NoPrompt)

        Write-Host ""
        Write-Host "[1/4] 正在检测 Steam 安装目录..." -ForegroundColor Yellow
        $steamDir = Resolve-SteamDir -NoPrompt:$NoPrompt
        $steamExe = Join-Path $steamDir "steam.exe"
        if (-not (Test-Path -LiteralPath $steamExe -PathType Leaf)) {
            throw "未在目标目录找到 steam.exe，请确认路径是否正确：$steamDir"
        }

        $steamRunning = $false
        try {
            if (Get-Process -Name "steam" -ErrorAction SilentlyContinue) {
                $steamRunning = $true
            }
        } catch { }
        Write-Host "      Steam 目录：$steamDir"
        if ($steamRunning) {
            Write-Host "      运行状态：Steam 正在运行（将自动处理占用，重启后生效）" -ForegroundColor DarkYellow
        } else {
            Write-Host "      运行状态：Steam 未运行（安装后直接启动即可生效）" -ForegroundColor Green
        }

        $tempDir = Join-Path $env:TEMP ("SteamNonSteamNotify_" + [Guid]::NewGuid().ToString("N"))
        New-Item -ItemType Directory -Force -Path $tempDir | Out-Null

        try {
            Write-Host ""
            Write-Host "[2/4] 正在从 GitHub Release 下载最新 wsock32.dll 与校验文件..." -ForegroundColor Yellow
            $sumsFile = Join-Path $tempDir "SHA256SUMS.txt"
            $dllFile = Join-Path $tempDir "wsock32.dll"

            [void](Invoke-DownloadWithFallback -FileName "SHA256SUMS.txt" -OutFile $sumsFile)
            [void](Invoke-DownloadWithFallback -FileName "wsock32.dll" -OutFile $dllFile)

            $expectedHash = Get-ExpectedSha256 -SumsPath $sumsFile -TargetFileName "wsock32.dll"
            $actualHash = (Get-FileHash -LiteralPath $dllFile -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($actualHash -ne $expectedHash) {
                throw "SHA-256 校验未通过！已中止安装（未改动 Steam 目录）。`n预期：$expectedHash`n实际：$actualHash"
            }
            $dllSize = (Get-Item -LiteralPath $dllFile).Length
            Write-Host "      校验通过：$dllSize 字节 ($([Math]::Round($dllSize / 1KB, 1)) KB)" -ForegroundColor Green
            Write-Host "      SHA-256 ：$actualHash"

            Write-Host ""
            Write-Host "[3/4] 正在清理旧文件并写入 wsock32.dll..." -ForegroundColor Yellow
            $dstDll = Join-Path $steamDir "wsock32.dll"
            $renamedLocked = $false

            Get-ChildItem -LiteralPath $steamDir -Filter "wsock32.dll.old*" -ErrorAction SilentlyContinue | ForEach-Object {
                try {
                    Remove-Item -LiteralPath $_.FullName -Force -ErrorAction Stop
                    Write-Host "      已清理旧备份：$($_.Name)"
                } catch {
                    Write-Host "      旧备份仍被占用，暂跳过：$($_.Name)" -ForegroundColor DarkGray
                }
            }

            $stalePsapi = Join-Path $steamDir "psapi.dll"
            if (Test-Path -LiteralPath $stalePsapi -PathType Leaf) {
                try {
                    Remove-Item -LiteralPath $stalePsapi -Force -ErrorAction Stop
                    Write-Host "      已清理旧版残留：psapi.dll"
                } catch {
                    Write-Host "      旧版 psapi.dll 暂无法删除：$($_.Exception.Message)" -ForegroundColor DarkYellow
                }
            }

            try {
                Copy-Item -LiteralPath $dllFile -Destination $dstDll -Force -ErrorAction Stop
            } catch {
                if (Test-Path -LiteralPath $dstDll -PathType Leaf) {
                    $backupPath = Join-Path $steamDir "wsock32.dll.old"
                    if (Test-Path -LiteralPath $backupPath -PathType Leaf) {
                        try {
                            Remove-Item -LiteralPath $backupPath -Force -ErrorAction Stop
                        } catch {
                            $stamp = Get-Date -Format "yyyyMMddHHmmss"
                            $backupPath = Join-Path $steamDir "wsock32.dll.old.$stamp"
                        }
                    }
                    Move-Item -LiteralPath $dstDll -Destination $backupPath -Force -ErrorAction Stop
                    Write-Host "      检测到旧版 wsock32.dll 正被占用，已重命名为：$(Split-Path -Leaf $backupPath)" -ForegroundColor DarkYellow
                    Copy-Item -LiteralPath $dllFile -Destination $dstDll -Force -ErrorAction Stop
                    $renamedLocked = $true
                } else {
                    throw
                }
            }

            Write-Host ""
            Write-Host "[4/4] 正在复核安装结果..." -ForegroundColor Yellow
            $installedHash = (Get-FileHash -LiteralPath $dstDll -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($installedHash -ne $expectedHash) {
                throw "安装复核失败：目标文件 SHA-256 与校验值不一致！"
            }

            Write-Host ""
            Write-Host "==================================================" -ForegroundColor Green
            Write-Host "  安装 / 更新成功！SHA-256 校验通过" -ForegroundColor Green
            Write-Host "==================================================" -ForegroundColor Green
            Write-Host "目标文件：$dstDll"
            Write-Host "运行日志：$(Join-Path $steamDir 'spacewar_broadcast.log')"
            Write-Host "可选配置：$(Join-Path $steamDir 'spacewar_broadcast.ini')"
            Write-Host "安全确认：未修改 dwmapi.dll / xinput1_4.dll / OpenSteamTool.dll / opensteamtool.toml，也未强制结束 Steam。"
            if ($renamedLocked -or $steamRunning) {
                Write-Host "下一步：请完全退出并重新启动 Steam，新版 wsock32.dll 即可生效。" -ForegroundColor Cyan
            } else {
                Write-Host "下一步：直接启动 Steam 即可生效。" -ForegroundColor Cyan
            }
        } finally {
            if (Test-Path -LiteralPath $tempDir) {
                Remove-Item -LiteralPath $tempDir -Recurse -Force -ErrorAction SilentlyContinue
            }
        }
    }

    function Invoke-Uninstall {
        param([switch]$NoPrompt)

        Write-Host ""
        Write-Host "[1/3] 正在检测 Steam 安装目录..." -ForegroundColor Yellow
        $steamDir = Resolve-SteamDir -NoPrompt:$NoPrompt
        Write-Host "      Steam 目录：$steamDir"

        Write-Host ""
        Write-Host "[2/3] 正在移除 wsock32.dll 与相关残留..." -ForegroundColor Yellow
        $lockedWarning = $false

        $wsockDst = Join-Path $steamDir "wsock32.dll"
        if (Test-Path -LiteralPath $wsockDst -PathType Leaf) {
            try {
                Remove-Item -LiteralPath $wsockDst -Force -ErrorAction Stop
                Write-Host "      已删除：$wsockDst"
            } catch {
                $backupPath = Join-Path $steamDir "wsock32.dll.old"
                if (Test-Path -LiteralPath $backupPath -PathType Leaf) {
                    try {
                        Remove-Item -LiteralPath $backupPath -Force -ErrorAction Stop
                    } catch {
                        $stamp = Get-Date -Format "yyyyMMddHHmmss"
                        $backupPath = Join-Path $steamDir "wsock32.dll.old.$stamp"
                    }
                }
                Move-Item -LiteralPath $wsockDst -Destination $backupPath -Force -ErrorAction Stop
                Write-Host "      wsock32.dll 正被运行中的 Steam 占用，已重命名为：$(Split-Path -Leaf $backupPath)" -ForegroundColor DarkYellow
                $lockedWarning = $true
            }
        } else {
            Write-Host "      不存在，跳过：wsock32.dll" -ForegroundColor DarkGray
        }

        foreach ($name in @("psapi.dll", "spacewar_broadcast.log")) {
            $target = Join-Path $steamDir $name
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

        Get-ChildItem -LiteralPath $steamDir -Filter "wsock32.dll.old*" -ErrorAction SilentlyContinue | ForEach-Object {
            try {
                Remove-Item -LiteralPath $_.FullName -Force -ErrorAction Stop
                Write-Host "      已删除旧备份：$($_.Name)"
            } catch {
                Write-Host "      旧备份仍被占用，暂跳过：$($_.Name)" -ForegroundColor DarkYellow
                $lockedWarning = $true
            }
        }

        Write-Host ""
        Write-Host "[3/3] 正在检查可选配置文件..." -ForegroundColor Yellow
        $iniPath = Join-Path $steamDir "spacewar_broadcast.ini"
        if (Test-Path -LiteralPath $iniPath -PathType Leaf) {
            $deleteIni = $false
            if (-not $NoPrompt) {
                $ans = Read-Host "      检测到 spacewar_broadcast.ini，是否一并删除？[y/N]"
                if ($ans -match "^(y|yes)$") {
                    $deleteIni = $true
                }
            }
            if ($deleteIni) {
                Remove-Item -LiteralPath $iniPath -Force
                Write-Host "      已删除：$iniPath"
            } else {
                Write-Host "      已保留配置文件：$iniPath"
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
            Write-Host "提示：请完全退出并重启 Steam，随后可再次运行卸载以彻底清除 .old 备份。" -ForegroundColor Cyan
        }
    }

    function Show-Status {
        param([switch]$NoPrompt)

        Write-Host ""
        $steamDir = Resolve-SteamDir -NoPrompt:$NoPrompt
        Write-Host "==================================================" -ForegroundColor Cyan
        Write-Host "  当前状态" -ForegroundColor Cyan
        Write-Host "==================================================" -ForegroundColor Cyan
        Write-Host "Steam 目录：$steamDir"

        $wsock = Join-Path $steamDir "wsock32.dll"
        if (Test-Path -LiteralPath $wsock -PathType Leaf) {
            $item = Get-Item -LiteralPath $wsock
            $hash = (Get-FileHash -LiteralPath $wsock -Algorithm SHA256).Hash.ToLowerInvariant()
            Write-Host "wsock32.dll：已安装（$($item.Length) 字节，SHA-256: $hash）" -ForegroundColor Green
        } else {
            Write-Host "wsock32.dll：未安装" -ForegroundColor DarkYellow
        }

        $ost = Join-Path $steamDir "OpenSteamTool.dll"
        if (Test-Path -LiteralPath $ost -PathType Leaf) {
            Write-Host "OpenSteamTool.dll：已检测到" -ForegroundColor Green
        } else {
            Write-Host "OpenSteamTool.dll：未检测到（将独立运行）" -ForegroundColor DarkGray
        }

        $log = Join-Path $steamDir "spacewar_broadcast.log"
        Write-Host ""
        if (Test-Path -LiteralPath $log -PathType Leaf) {
            Write-Host "最近日志（最后 15 行）：" -ForegroundColor Yellow
            Get-Content -LiteralPath $log -Tail 15 | ForEach-Object { Write-Host "  $_" }
        } else {
            Write-Host "运行日志：暂未生成（启动 Steam 后生成）" -ForegroundColor DarkGray
        }
    }

    Write-Host "==================================================" -ForegroundColor Cyan
    Write-Host "  Steam 非 Steam 游戏游玩弹窗修复工具 (Steam-NonSteam-Notify)" -ForegroundColor Cyan
    Write-Host "  仓库：https://github.com/$Repo" -ForegroundColor Cyan
    Write-Host "==================================================" -ForegroundColor Cyan

    $action = $env:SNS480_ACTION
    if (-not [string]::IsNullOrWhiteSpace($action)) {
        switch ($action.Trim().ToLowerInvariant()) {
            "install" { Invoke-Install -NoPrompt }
            "uninstall" { Invoke-Uninstall -NoPrompt }
            "status" { Show-Status -NoPrompt }
            default { throw "未知 SNS480_ACTION 值：$action（支持 install / uninstall / status）" }
        }
        return
    }

    Write-Host ""
    Write-Host "  [1] 安装 / 更新 wsock32.dll（推荐）"
    Write-Host "  [2] 卸载 wsock32.dll（保留 OpenSteamTool）"
    Write-Host "  [3] 查看当前 Steam 安装状态与日志"
    Write-Host "  [0] 退出"
    Write-Host ""

    $choice = Read-Host "请输入编号 [0-3]（默认 1）"
    if ([string]::IsNullOrWhiteSpace($choice)) {
        $choice = "1"
    }

    switch ($choice.Trim()) {
        "1" { Invoke-Install }
        "2" { Invoke-Uninstall }
        "3" { Show-Status }
        "0" { Write-Host "已退出。" }
        default { Write-Host "无效选项：$choice" -ForegroundColor Red }
    }
}
