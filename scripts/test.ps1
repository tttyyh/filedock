param([switch]$Offline)
$ErrorActionPreference = "Stop"
$ProjectRoot = Split-Path -Parent $PSScriptRoot
& (Join-Path $PSScriptRoot "build.ps1")
& (Join-Path $ProjectRoot "build\Release\filedock_service_tests.exe") (Join-Path $ProjectRoot "web")
if ($LASTEXITCODE -ne 0) { throw "Service scenario tests failed." }
$Node = Get-Command node -ErrorAction SilentlyContinue
if (-not $Node) { throw "Install Node.js to run browser hash reference tests." }
& $Node.Source (Join-Path $ProjectRoot "tests\hash.test.js")
if ($LASTEXITCODE -ne 0) { throw "SHA-256 reference tests failed." }
& $Node.Source --check (Join-Path $ProjectRoot "web\app.js")
if ($LASTEXITCODE -ne 0) { throw "JavaScript syntax check failed." }
if (-not $Offline) {
    $Python = Get-Command python -ErrorAction SilentlyContinue
    if (-not $Python) { throw "Install Python 3 for HTTP tests." }
    & $Python.Source (Join-Path $ProjectRoot "tests\integration.py") --exe (Join-Path $ProjectRoot "build\Release\filedock.exe") --web (Join-Path $ProjectRoot "web")
    if ($LASTEXITCODE -ne 0) { throw "HTTP tests failed. A blocked loopback connection is not a pass." }
}
