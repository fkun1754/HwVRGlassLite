# 编译 XGlassDesktop 桌面模式 DesktopMode.exe（MinGW-w64，静态链接；PE 导入表只留系统 DLL）
$ErrorActionPreference = 'Stop'
$gpp = if (Test-Path 'C:\mingw64\bin\g++.exe') { 'C:\mingw64\bin\g++.exe' } else { (Get-Command g++ -ErrorAction SilentlyContinue).Source }
$windres = if (Test-Path 'C:\mingw64\bin\windres.exe') { 'C:\mingw64\bin\windres.exe' } else { (Get-Command windres -ErrorAction SilentlyContinue).Source }
if (-not $gpp -or -not (Test-Path $gpp)) { throw "找不到 g++ 编译器（请安装 MinGW-w64 并加入 PATH）" }
if (-not $windres -or -not (Test-Path $windres)) { throw "找不到 windres 工具（请安装 MinGW-w64 并加入 PATH）" }

& $windres "$PSScriptRoot\app.rc" -O coff -o "$PSScriptRoot\app_res.o"
$src = Get-ChildItem -Path "$PSScriptRoot\src" -Filter *.cpp | ForEach-Object { $_.FullName }
& $gpp -O2 -s -static -municode -mwindows -o "$PSScriptRoot\DesktopMode.exe" $src "$PSScriptRoot\app_res.o" `
    -I"$PSScriptRoot\src" -I"$PSScriptRoot\.." `
    -ld3d11 -ldxgi -ld3dcompiler -lwindowscodecs -lole32 -luuid -lsetupapi -lhid -lstrmiids `
    -lshell32 -ladvapi32 -lcomctl32 -lwbemuuid -loleaut32 -lpdh -lwinmm -static-libgcc -static-libstdc++
if ($LASTEXITCODE -ne 0) { throw "编译失败 exit=$LASTEXITCODE" }
Write-Host ("编译完成: DesktopMode.exe  " + (Get-Item "$PSScriptRoot\DesktopMode.exe").Length + " 字节")
