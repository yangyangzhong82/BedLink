$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$goCommand = Get-Command go -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
if ($goCommand) {
    $go = $goCommand.Source
} else {
    $go = Join-Path $root 'build/bedlink-go/go/bin/go.exe'
    if (-not (Test-Path -LiteralPath $go)) {
        throw 'Go 1.25+ is required to build check-room.exe.'
    }
}

$exe = Join-Path $root 'bin/check-room.exe'
& $go -C (Join-Path $PSScriptRoot 'check-room') build -o $exe .
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $exe @args
exit $LASTEXITCODE
