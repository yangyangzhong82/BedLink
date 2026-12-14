# Copy this file next to bedlink-server.exe and the existing bedlink-server.json.
[CmdletBinding()]
param(
    [string]$PublicHost,
    [uint16]$ListenPort,
    [uint16[]]$RelayPorts,
    [switch]$Tcp,
    [string]$ServerDir = $PSScriptRoot
)

$ErrorActionPreference = 'Stop'
$exe = Join-Path $ServerDir 'bedlink-server.exe'
$base = Join-Path $ServerDir 'bedlink-server.json'
$target = Join-Path $ServerDir 'bedlink-server.nat.json'
if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Missing $exe" }
if (Test-Path -LiteralPath $target) {
    if ($PublicHost -or $ListenPort -or $RelayPorts -or $Tcp) {
        throw "Not overwriting $target. Edit it directly and run this script without TURN parameters."
    }
} else {
    if (!$PublicHost -or !$ListenPort -or !$RelayPorts) {
        throw 'First run: specify -PublicHost, -ListenPort and -RelayPorts (comma-separated UDP ports).'
    }
    $ports = @($ListenPort) + @($RelayPorts)
    if ($ports -contains 0 -or @($ports | Sort-Object -Unique).Count -ne $ports.Count) {
        throw 'Listener and relay ports must be nonzero and distinct.'
    }
    $config = Get-Content -LiteralPath $base -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($config.turn.urls -or $config.turn.staticAuthSecret -or $config.embeddedTurn.enabled) {
        throw 'Existing TURN config detected. Configure the server manually instead.'
    }
    $config | Add-Member -Force -NotePropertyName embeddedTurn -NotePropertyValue ([ordered]@{
        enabled = $true
        publicHost = $PublicHost
        listenPort = $ListenPort
        relayPorts = @($RelayPorts)
        tcp = $Tcp.IsPresent
        maxBandwidthMbps = 25
        maxSessionBandwidthMbps = 5
    })
    $json = $config | ConvertTo-Json -Depth 10
    $file = [IO.File]::Open($target, 'CreateNew', 'Write', 'None')
    try {
        $bytes = [Text.Encoding]::UTF8.GetBytes($json)
        $file.Write($bytes, 0, $bytes.Length)
    } finally {
        $file.Dispose()
    }
    Write-Host "Created $target. Next time run this script without TURN parameters."
}
& $exe -config $target
exit $LASTEXITCODE
