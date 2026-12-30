<#
.SYNOPSIS
    编译并校验 Steam-NonSteam-Notify (dist\wsock32.dll)。
#>
$ErrorActionPreference = "Stop"

function Find-MinGwBinDir {
    # 1. 优先使用环境变量 MINGW_BIN
    if (-not [string]::IsNullOrWhiteSpace($env:MINGW_BIN)) {
        $cand = $env:MINGW_BIN.Trim().Trim('"')
        if (Test-Path -LiteralPath (Join-Path $cand "g++.exe") -PathType Leaf) {
            return $cand
        }
        throw "环境变量 MINGW_BIN 指向的目录未找到 g++.exe：$cand"
    }

    # 2. 从 PATH 查找 g++.exe
    $gppCmd = Get-Command "g++.exe" -ErrorAction SilentlyContinue
    if ($gppCmd -and $gppCmd.Source) {
        return (Split-Path -Parent $gppCmd.Source)
    }

    # 3. 从 WinGet 安装目录查找 WinLibs
    if (-not [string]::IsNullOrWhiteSpace($env:LOCALAPPDATA)) {
        $wingetPkgs = Join-Path $env:LOCALAPPDATA "Microsoft\WinGet\Packages"
        if (Test-Path -LiteralPath $wingetPkgs -PathType Container) {
            $match = Get-ChildItem -LiteralPath $wingetPkgs -Directory -Filter "BrechtSanders.WinLibs*" -ErrorAction SilentlyContinue |
                ForEach-Object { Join-Path $_.FullName "mingw64\bin" } |
                Where-Object { Test-Path -LiteralPath (Join-Path $_ "g++.exe") -PathType Leaf } |
                Select-Object -First 1
            if ($match) {
                return $match
            }
        }
    }

    # 4. 常见 MSYS2 安装位置
    foreach ($dir in @("C:\msys64\ucrt64\bin", "C:\msys64\mingw64\bin")) {
        if (Test-Path -LiteralPath (Join-Path $dir "g++.exe") -PathType Leaf) {
            return $dir
        }
    }

    throw "未找到 MinGW-w64 工具链（g++.exe）。请将其加入 PATH、安装 WinLibs/MSYS2，或设置 MINGW_BIN 环境变量。"
}

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$mingw = Find-MinGwBinDir
Write-Host "==> 使用 MinGW-w64 工具链：$mingw"
$gcc = Join-Path $mingw "gcc.exe"
$gpp = Join-Path $mingw "g++.exe"
$objdump = Join-Path $mingw "objdump.exe"

if (-not (Test-Path -LiteralPath $gpp)) {
    throw "未找到 MinGW-w64 g++ 编译器：$gpp"
}

$dist = Join-Path $root "dist"
$build = Join-Path $root "build"
New-Item -ItemType Directory -Force -Path $dist, $build | Out-Null

$mhInc = Join-Path $root "third_party\minhook\include"
$mhSrc = Join-Path $root "third_party\minhook\src"
$srcDir = Join-Path $root "src"

Write-Host "==> 正在编译 MinHook C 源码..."
$mhObjs = @()
foreach ($rel in @("buffer.c", "hook.c", "trampoline.c", "hde\hde64.c")) {
    $cFile = Join-Path $mhSrc $rel
    $objName = ($rel -replace "[\\/]", "_") + ".o"
    $objFile = Join-Path $build $objName
    & $gcc -O2 -Wall -I $mhInc -I $mhSrc -c $cFile -o $objFile
    if ($LASTEXITCODE -ne 0) { throw "编译失败：$rel" }
    $mhObjs += $objFile
}

Write-Host "==> 正在编译并链接 dist\wsock32.dll..."
$dllOut = Join-Path $dist "wsock32.dll"
$cppFiles = @(
    (Join-Path $srcDir "dllmain.cpp"),
    (Join-Path $srcDir "detours_chain.cpp"),
    (Join-Path $srcDir "wsock32_proxy.cpp"),
    (Join-Path $srcDir "protobuf_rewriter.cpp"),
    (Join-Path $srcDir "pattern_resolver.cpp"),
    (Join-Path $srcDir "config_log.cpp")
)
$defFile = Join-Path $srcDir "wsock32.def"

& $gpp -O2 -std=c++17 -Wall -Wextra -shared `
    -I $mhInc -I $srcDir `
    $cppFiles $mhObjs $defFile `
    -static -static-libgcc -static-libstdc++ `
    -lwinhttp -lbcrypt "-Wl,--enable-stdcall-fixup" "-Wl,--kill-at" -s `
    -o $dllOut
if ($LASTEXITCODE -ne 0) { throw "链接 wsock32.dll 失败" }

Write-Host "==> 正在编译并运行单元测试..."
$testRewriter = Join-Path $build "test_rewriter.exe"
& $gpp -O2 -std=c++17 -Wall -Wextra `
    -I $srcDir `
    (Join-Path $root "tests\test_rewriter.cpp") `
    (Join-Path $srcDir "protobuf_rewriter.cpp") `
    (Join-Path $srcDir "pattern_resolver.cpp") `
    (Join-Path $srcDir "config_log.cpp") `
    -static -static-libgcc -static-libstdc++ `
    -lwinhttp -lbcrypt `
    -o $testRewriter
if ($LASTEXITCODE -ne 0) { throw "编译 test_rewriter.exe 失败" }

& $testRewriter
if ($LASTEXITCODE -ne 0) { throw "test_rewriter.exe 测试未通过" }

$testChain = Join-Path $build "test_detours_chain.exe"
& $gpp -O2 -std=c++17 -Wall -Wextra `
    -I $mhInc -I $srcDir `
    (Join-Path $root "tests\test_detours_chain.cpp") `
    (Join-Path $srcDir "detours_chain.cpp") `
    $mhObjs `
    -static -static-libgcc -static-libstdc++ `
    -o $testChain
if ($LASTEXITCODE -ne 0) { throw "编译 test_detours_chain.exe 失败" }

& $testChain
if ($LASTEXITCODE -ne 0) { throw "test_detours_chain.exe 测试未通过" }

$testLoad = Join-Path $build "test_load_wsock32.exe"
& $gpp -O2 -std=c++17 -Wall -Wextra `
    (Join-Path $root "tests\test_load_wsock32.cpp") `
    -static -static-libgcc -static-libstdc++ `
    -o $testLoad
if ($LASTEXITCODE -ne 0) { throw "编译 test_load_wsock32.exe 失败" }

Push-Location $root
try {
    & $testLoad
    if ($LASTEXITCODE -ne 0) { throw "test_load_wsock32.exe 测试未通过" }
} finally {
    Pop-Location
}

Write-Host "==> 正在校验 PE 导出表与 DLL 依赖..."
$dump = & $objdump -p $dllOut
$dllImports = $dump | Select-String "DLL Name:"
Write-Host "已导入的系统 DLL："
$dllImports | ForEach-Object { Write-Host "  $($_.Line.Trim())" }

$badImports = $dllImports | Where-Object { $_.Line -match "libgcc|libstdc|libwinpthread" }
if ($badImports) {
    throw "检测到非预期的 MinGW 运行库依赖：$badImports"
}

$forwarders = $dump | Select-String "Forwarder RVA -- (ws2_32|MSWSOCK)\."
Write-Host "转发导出数量：$($forwarders.Count)（预期 71）"
if ($forwarders.Count -ne 71) {
    throw "转发导出数量不符，预期 71，实际 $($forwarders.Count)"
}

$localExports = $dump | Select-String "Export RVA"
Write-Host "本地代理导出数量：$($localExports.Count)（预期 4）"
if ($localExports.Count -ne 4) {
    throw "本地代理导出数量不符（getsockopt/recv/recvfrom/setsockopt），预期 4，实际 $($localExports.Count)"
}

foreach ($sym in @("getsockopt", "recv", "recvfrom", "setsockopt")) {
    if (-not ($dump | Select-String "\b$sym$")) {
        throw "缺少本地代理导出符号：$sym"
    }
}

foreach ($ordLine in @("\+base\[1141\].*MSWSOCK\.AcceptEx", "\+base\[1142\].*MSWSOCK\.GetAcceptExSockaddrs")) {
    if (-not ($dump | Select-String $ordLine)) {
        throw "缺少预期的序号转发导出：$ordLine"
    }
}

$sizeKB = [Math]::Round((Get-Item -LiteralPath $dllOut).Length / 1KB, 1)
Write-Host "==> 构建与全部校验通过：$dllOut ($sizeKB KB)" -ForegroundColor Green
