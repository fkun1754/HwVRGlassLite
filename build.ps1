# 编译 XGlassDesktop（MinGW-w64，静态链接）
$ErrorActionPreference = 'Stop'
$gpp = if (Test-Path 'C:\mingw64\bin\g++.exe') { 'C:\mingw64\bin\g++.exe' } else { (Get-Command g++ -ErrorAction SilentlyContinue).Source }
$windres = if (Test-Path 'C:\mingw64\bin\windres.exe') { 'C:\mingw64\bin\windres.exe' } else { (Get-Command windres -ErrorAction SilentlyContinue).Source }
if (-not $gpp -or -not (Test-Path $gpp)) { throw "找不到 g++ 编译器（请安装 MinGW-w64 并加入 PATH）" }
if (-not $windres -or -not (Test-Path $windres)) { throw "找不到 windres 工具（请安装 MinGW-w64 并加入 PATH）" }

& $windres app.rc -O coff -o app_res.o
& $gpp -O2 -static -municode -mwindows -o XGlassDesktop.exe main.cpp app_res.o `
    -I. -lsetupapi -lhid -lshell32 -lole32 -lcomctl32 -lcomdlg32 -ladvapi32 -ld3d11 -lwindowscodecs -luuid -luxtheme -lwinhttp `
    -static-libgcc -static-libstdc++
if ($LASTEXITCODE -ne 0) { throw "编译失败 exit=$LASTEXITCODE" }
Write-Host ("编译完成: XGlassDesktop.exe  " + (Get-Item XGlassDesktop.exe).Length + " 字节")
