$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$goCommand = Get-Command go -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
if ($goCommand) {
    $go = $goCommand.Source
} else {
    $go = Join-Path $root 'build/bedlink-go/go/bin/go.exe'
    if (-not (Test-Path -LiteralPath $go)) {
        throw 'Go 1.24+ is required. Install Go and run check-lobby.ps1 again.'
    }
}

Push-Location (Join-Path $root 'server')
try {
    & $go test -v -count=1 -timeout=30s -run '^TestLobbySession$' ./internal/lobby
    $result = $LASTEXITCODE
} finally {
    Pop-Location
}
exit $result
