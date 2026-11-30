param([switch]$Test)
$ErrorActionPreference = "Stop"
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$CMakeCommand = Get-Command cmake -ErrorAction SilentlyContinue
if ($CMakeCommand) {
    $CMakeExe = $CMakeCommand.Source
} else {
    $VSWhereExe = Join-Path ([Environment]::GetFolderPath("ProgramFilesX86")) "Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path -LiteralPath $VSWhereExe)) { throw "Install Visual Studio 2022 with Desktop development with C++." }
    $VSInstall = & $VSWhereExe -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $VSInstall) { throw "Install the Desktop development with C++ workload and Windows SDK." }
    $CMakeExe = Join-Path $VSInstall "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
}
if (-not (Test-Path -LiteralPath $CMakeExe)) { throw "CMake not found. Enable C++ CMake tools in Visual Studio Installer." }
& $CMakeExe -S $ProjectRoot -B (Join-Path $ProjectRoot "build") -G "Visual Studio 17 2022" -A x64
if ($LASTEXITCODE -ne 0) { throw "CMake configuration failed." }
& $CMakeExe --build (Join-Path $ProjectRoot "build") --config Release --parallel 1 -- /nodeReuse:false
if ($LASTEXITCODE -ne 0) { throw "Build failed." }
if ($Test) {
    $TestExe = Join-Path (Split-Path -Parent $CMakeExe) "ctest.exe"
    & $TestExe --test-dir (Join-Path $ProjectRoot "build") -C Release --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "Tests failed." }
}
Write-Host "Built: $(Join-Path $ProjectRoot 'build\Release\filedock.exe')"
