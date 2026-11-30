param([int]$Port = 8787, [switch]$NoBrowser)
$ErrorActionPreference = "Stop"
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$Executable = Join-Path $ProjectRoot "build\Release\filedock.exe"
$NeedsBuild = -not (Test-Path -LiteralPath $Executable)
if (-not $NeedsBuild) {
    $BuiltAt = (Get-Item -LiteralPath $Executable).LastWriteTimeUtc
    $Sources = @(Get-ChildItem -LiteralPath (Join-Path $ProjectRoot "src") -File -Recurse)
    $Sources += Get-Item -LiteralPath (Join-Path $ProjectRoot "CMakeLists.txt")
    $NeedsBuild = @($Sources | Where-Object { $_.LastWriteTimeUtc -gt $BuiltAt }).Count -gt 0
}
if ($NeedsBuild) { & (Join-Path $PSScriptRoot "build.ps1") }
Write-Host "FileDock: http://127.0.0.1:$Port (Ctrl+C to stop)"
$ServerArgs = @("--port", "$Port", "--data", (Join-Path $ProjectRoot "data"), "--web", (Join-Path $ProjectRoot "web"))
if (-not $NoBrowser) { $ServerArgs += "--open-browser" }
& $Executable @ServerArgs
if ($LASTEXITCODE -ne 0) { throw "FileDock exited with code $LASTEXITCODE" }
