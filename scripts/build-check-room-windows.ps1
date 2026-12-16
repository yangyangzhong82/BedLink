param(
    [ValidateSet('amd64', 'arm64')]
    [string]$Architecture = 'amd64'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$goCommand = Get-Command go -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
if ($goCommand) {
    $go = $goCommand.Source
} else {
    $go = Join-Path $root 'build/bedlink-go/go/bin/go.exe'
    if (-not (Test-Path -LiteralPath $go)) {
        throw 'Go 1.25+ is required. Install Go and run build-check-room-windows.ps1 again.'
    }
}

$output = Join-Path $root "bin/check-room-windows-$Architecture.exe"
$previousGOOS = $env:GOOS
$previousGOARCH = $env:GOARCH
try {
    $env:GOOS = 'windows'
    $env:GOARCH = $Architecture
    & $go -C (Join-Path $PSScriptRoot 'check-room') build -o $output .
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
} finally {
    if ($null -eq $previousGOOS) { Remove-Item Env:GOOS -ErrorAction SilentlyContinue }
    else { $env:GOOS = $previousGOOS }
    if ($null -eq $previousGOARCH) { Remove-Item Env:GOARCH -ErrorAction SilentlyContinue }
    else { $env:GOARCH = $previousGOARCH }
}

Write-Host "Windows 测试程序已生成：$output"
