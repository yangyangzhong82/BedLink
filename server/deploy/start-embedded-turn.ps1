# Copy this file next to bedlink-server.exe and the existing bedlink-server.json.
[CmdletBinding()]
param(
    [string]$PublicHost,
    [uint16]$ListenPort,
    [switch]$SinglePort,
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
    if ($PublicHost -or $ListenPort -or $SinglePort -or $RelayPorts -or $Tcp) {
        throw "Not overwriting $target. Edit it directly and run this script without TURN parameters."
    }
} else {
    if (!$PublicHost -or !$ListenPort -or ($SinglePort.IsPresent -eq [bool]$RelayPorts)) {
        throw 'First run: specify -PublicHost, -ListenPort and either -SinglePort or -RelayPorts (comma-separated UDP ports).'
    }
    if (!$SinglePort) {
        $ports = @($ListenPort) + @($RelayPorts)
        if ($ports -contains 0 -or @($ports | Sort-Object -Unique).Count -ne $ports.Count) {
            throw 'Listener and relay ports must be nonzero and distinct.'
        }
    }
    $config = Get-Content -LiteralPath $base -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($config.turn.urls -or $config.turn.staticAuthSecret -or $config.embeddedTurn.enabled) {
        throw 'Existing TURN config detected. Configure the server manually instead.'
    }
    $embedded = [ordered]@{
        enabled = $true
        publicHost = $PublicHost
        listenPort = $ListenPort
        singlePort = $SinglePort.IsPresent
        tcp = $Tcp.IsPresent
        maxAllocations = 256
        maxSessionAllocations = 16
        maxBandwidthMbps = 25
        maxSessionBandwidthMbps = 5
    }
    if (!$SinglePort) { $embedded.relayPorts = @($RelayPorts) }
    $config | Add-Member -Force -NotePropertyName embeddedTurn -NotePropertyValue $embedded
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
