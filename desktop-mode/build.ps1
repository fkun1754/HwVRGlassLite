# 编译桌面模式（MinGW-w64，静态链接；PE 导入表只留系统 DLL）
$ErrorActionPreference = 'Stop'
$gpp = if (Test-Path 'C:\mingw64\bin\g++.exe') { 'C:\mingw64\bin\g++.exe' } else { (Get-Command g++ -ErrorAction SilentlyContinue).Source }
if (-not $gpp -or -not (Test-Path $gpp)) { throw "找不到 g++ 编译器（请安装 MinGW-w64 并加入 PATH）" }

$src = Get-ChildItem -Path "$PSScriptRoot\src" -Filter *.cpp | ForEach-Object { $_.FullName }
& $gpp -O2 -s -static -municode -mwindows -o "$PSScriptRoot\HwVRDesktop.exe" $src `
    -I"$PSScriptRoot\src" -I"$PSScriptRoot\.." `
    -ld3d11 -ldxgi -ld3dcompiler -lwindowscodecs -lole32 -luuid -lsetupapi -lhid -lstrmiids `
    -lshell32 -ladvapi32 -lcomctl32 -lwbemuuid -loleaut32 -lpdh -lwinmm -static-libgcc -static-libstdc++
if ($LASTEXITCODE -ne 0) { throw "编译失败 exit=$LASTEXITCODE" }
Write-Host ("编译完成: HwVRDesktop.exe  " + (Get-Item "$PSScriptRoot\HwVRDesktop.exe").Length + " 字节")
