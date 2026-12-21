# BatteryTray 构建脚本
# 依赖：LLVM-MinGW (UCRT)，可通过 winget install MartinStorsjo.LLVM-MinGW.UCRT 安装
# 用法：pwsh -NoProfile -File .\build.ps1

param(
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'

function Find-ToolchainBin {
    $cmd = Get-Command clang.exe -ErrorAction SilentlyContinue
    if ($cmd) { return Split-Path $cmd.Source -Parent }

    $pkgRoot = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW.UCRT*" -Directory -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if ($pkgRoot) {
        $clang = Get-ChildItem $pkgRoot.FullName -Recurse -Filter clang.exe -ErrorAction SilentlyContinue |
            Select-Object -First 1
        if ($clang) { return $clang.DirectoryName }
    }
    throw "未找到 LLVM-MinGW。请先运行: winget install MartinStorsjo.LLVM-MinGW.UCRT"
}

$bin = Find-ToolchainBin
Write-Host "toolchain: $bin"

$root = $PSScriptRoot
$build = Join-Path $root 'build'
if ($Clean -and (Test-Path $build)) { Remove-Item $build -Recurse -Force }
New-Item -ItemType Directory -Force -Path $build | Out-Null

$windres = Join-Path $bin 'x86_64-w64-mingw32-windres.exe'
$res = Join-Path $build 'app_res.o'
& $windres -I (Join-Path $root 'src') (Join-Path $root 'src\app.rc') -O coff -o $res
if ($LASTEXITCODE -ne 0) { throw "windres 失败" }

$out = Join-Path $build 'BatteryTray.exe'
$libs = @('-lhid', '-lsetupapi', '-lbthprops', '-luser32', '-lgdi32', '-lshell32',
          '-ladvapi32', '-luuid', '-lole32', '-lgdiplus')
& (Join-Path $bin 'clang++.exe') -std=c++17 -O2 -s -static -municode -mwindows `
    -o $out (Join-Path $root 'src\main.cpp') $res @libs
if ($LASTEXITCODE -ne 0) { throw "编译失败" }

# 本机自签名（CN=johnhowe Local Tools），存在则签名
$cert = Get-ChildItem Cert:\CurrentUser\My -CodeSigningCert -ErrorAction SilentlyContinue |
    Where-Object { $_.Subject -eq 'CN=johnhowe Local Tools' } | Select-Object -First 1
if ($cert) {
    $sig = Set-AuthenticodeSignature $out -Certificate $cert -HashAlgorithm SHA256
    Write-Host "sign: $($sig.Status)"
}

$size = [math]::Round((Get-Item $out).Length / 1KB)
Write-Host "OK -> $out ($size KB)"
