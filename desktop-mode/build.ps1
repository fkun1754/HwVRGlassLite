# 编译桌面模式（MinGW-w64，静态链接；PE 导入表只留系统 DLL）
$ErrorActionPreference = 'Stop'
$gpp = 'C:\mingw64\bin\g++.exe'
if (-not (Test-Path $gpp)) { throw "找不到编译器: $gpp" }

$src = Get-ChildItem -Path "$PSScriptRoot\src" -Filter *.cpp | ForEach-Object { $_.FullName }
& $gpp -O2 -s -static -municode -mwindows -o "$PSScriptRoot\HwVRDesktop.exe" $src `
    -I"$PSScriptRoot\src" -I"$PSScriptRoot\.." `
    -ld3d11 -ldxgi -ld3dcompiler -lwindowscodecs -lole32 -luuid -lsetupapi -lhid -lstrmiids `
    -lshell32 -ladvapi32 -lcomctl32 -lwbemuuid -loleaut32 -lpdh -static-libgcc -static-libstdc++
if ($LASTEXITCODE -ne 0) { throw "编译失败 exit=$LASTEXITCODE" }
Write-Host ("编译完成: HwVRDesktop.exe  " + (Get-Item "$PSScriptRoot\HwVRDesktop.exe").Length + " 字节")
