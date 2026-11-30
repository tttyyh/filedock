$ErrorActionPreference = "Stop"
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$ToolRoot = Join-Path $ProjectRoot "build\browser-tools"
$Node = Get-Command node -ErrorAction SilentlyContinue
$Npm = Get-Command npm.cmd -ErrorAction SilentlyContinue
if (-not $Node -or -not $Npm) { throw "Node.js and npm are required only for browser tests." }
& $Npm.Source install --prefix $ToolRoot --ignore-scripts --no-audit --no-fund playwright@1.57.0
if ($LASTEXITCODE -ne 0) { throw "Browser test dependency installation failed." }
& $Node.Source (Join-Path $ToolRoot "node_modules\playwright\cli.js") install chromium --only-shell
if ($LASTEXITCODE -ne 0) { throw "Chromium installation failed." }
& $Node.Source --test --test-concurrency=1 (Join-Path $ProjectRoot "tests\browser.test.cjs")
if ($LASTEXITCODE -ne 0) { throw "Browser acceptance tests failed. See build\browser-evidence." }
