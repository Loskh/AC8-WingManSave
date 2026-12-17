param(
    [switch]$Deploy,
    [string]$GameModDir = 'D:\SteamLibrary\steamapps\common\ACE COMBAT 8\Game\Binaries\Win64\ue4ss\Mods\AC8WingManSave'
)
$ErrorActionPreference = 'Stop'

$Root = $PSScriptRoot
$BuildDir = Join-Path $Root 'build'
$DllDir = Join-Path $Root 'dlls'
New-Item -ItemType Directory -Path $BuildDir -Force | Out-Null
New-Item -ItemType Directory -Path $DllDir -Force | Out-Null

$vcvarsCandidates = @(
    'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat',
    'D:\Coding\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat'
)
$vcvars = $vcvarsCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $vcvars) {
    throw "vcvars64.bat not found in candidate Visual Studio paths."
}

$batchPath = Join-Path $BuildDir 'do_build.cmd'
$batchContent = @"
@echo off
call "$vcvars"
if errorlevel 1 exit /b 1
lib.exe /nologo /machine:x64 /def:"$Root\src\ue4ss.def" /out:"$BuildDir\ue4ss.lib"
if errorlevel 1 exit /b 1
cl.exe /nologo /LD /MD /O2 /W4 /WX /EHsc /std:c++20 /utf-8 "$Root\src\main.cpp" /Fe:"$DllDir\main.dll" /Fo:"$BuildDir\\" /link /implib:"$BuildDir\main_exports.lib" "$BuildDir\ue4ss.lib" kernel32.lib user32.lib
if errorlevel 1 exit /b 1
"@
Set-Content -Path $batchPath -Value $batchContent -Encoding ASCII

cmd.exe /c "`"$batchPath`""
if ($LASTEXITCODE -ne 0) {
    throw "Build failed with exit code $LASTEXITCODE"
}
if (-not (Test-Path (Join-Path $DllDir 'main.dll'))) {
    throw "Build finished without producing $DllDir\main.dll"
}
Write-Output "Built $DllDir\main.dll"

if ($Deploy) {
    $TargetDllDir = Join-Path $GameModDir 'dlls'
    New-Item -ItemType Directory -Path $TargetDllDir -Force | Out-Null
    Copy-Item -Path (Join-Path $DllDir 'main.dll') -Destination (Join-Path $TargetDllDir 'main.dll') -Force
    Copy-Item -Path (Join-Path $Root 'enabled.txt') -Destination (Join-Path $GameModDir 'enabled.txt') -Force
    if (-not (Test-Path (Join-Path $GameModDir 'config.ini'))) {
        Copy-Item -Path (Join-Path $Root 'config.ini') -Destination (Join-Path $GameModDir 'config.ini') -Force
    }
    Copy-Item -Path (Join-Path $Root 'README.md') -Destination (Join-Path $GameModDir 'README.md') -Force
    Write-Output "Deployed to $GameModDir"
}
