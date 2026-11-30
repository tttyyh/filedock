param([int]$Port = 8787)
$ErrorActionPreference = "Stop"
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$Executable = Join-Path $ProjectRoot "build\Release\filedock.exe"
if (-not (Test-Path -LiteralPath $Executable)) { & (Join-Path $PSScriptRoot "build.ps1") }
Write-Host "Open http://127.0.0.1:$Port in your browser. Ctrl+C to stop."
& $Executable --port $Port --data (Join-Path $ProjectRoot "data") --web (Join-Path $ProjectRoot "web")
if ($LASTEXITCODE -ne 0) { throw "FileDock exited with code $LASTEXITCODE" }
