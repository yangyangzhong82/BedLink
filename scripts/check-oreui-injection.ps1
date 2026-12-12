param([string]$BundlePath)
$ErrorActionPreference = 'Stop'
if ($BundlePath) {
    if (Test-Path -LiteralPath $BundlePath -PathType Container) {
        $hbui = Join-Path $BundlePath 'dist/hbui'
        $html = Get-Content -LiteralPath (Join-Path $hbui 'index.html') -Raw -Encoding UTF8
        $names = @([regex]::Matches($html, 'index-[\w.-]+\.js\b') | ForEach-Object Value | Sort-Object -Unique)
        if ($names.Count -ne 1) { throw 'Expected a single index script in dist/hbui/index.html.' }
        $BundlePath = Join-Path $hbui $names[0]
    }
    $BundlePath = (Resolve-Path -LiteralPath $BundlePath).Path
    Write-Host "Checking client bundle: $BundlePath"
}
$root = Split-Path -Parent $PSScriptRoot
$clang = Get-Command clang++ -CommandType Application -ErrorAction Stop | Select-Object -First 1
$node = Get-Command node -CommandType Application -ErrorAction Stop | Select-Object -First 1
$temporaryDirectory = Join-Path ([System.IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
$executable = Join-Path $temporaryDirectory 'oreui-injection-check.exe'

New-Item -ItemType Directory -Path $temporaryDirectory | Out-Null
try {
    Push-Location $root
    try {
        if ($BundlePath) {
            & $node.Source scripts/oreui-runtime-check.cjs bundle $BundlePath
            if ($LASTEXITCODE -ne 0) { throw 'OreUI client component compatibility check failed.' }
        }
        & $node.Source scripts/oreui-runtime-check.cjs prepare $temporaryDirectory
        if ($LASTEXITCODE -ne 0) { throw 'OreUI page preparation failed.' }
        & $clang.Source -std=c++20 -Wall -Wextra -Werror -Isrc `
            src/ui/OreUIInjection.cpp scripts/oreui-injection-check.cpp `
            -o $executable
        if ($LASTEXITCODE -ne 0) { throw 'Could not compile the OreUI injection checks.' }

        if ($BundlePath) {
            & $executable $temporaryDirectory $BundlePath
        } else {
            & $executable $temporaryDirectory
        }
        if ($LASTEXITCODE -ne 0) { throw 'OreUI injection fixture checks failed.' }

        Get-ChildItem -LiteralPath $temporaryDirectory -Filter '*.js' | ForEach-Object {
            & $node.Source --check $_.FullName
            if ($LASTEXITCODE -ne 0) { throw "Generated JavaScript did not parse: $($_.Name)" }
        }

        & $node.Source scripts/oreui-runtime-check.cjs run $temporaryDirectory
        if ($LASTEXITCODE -ne 0) { throw 'OreUI runtime checks failed.' }
        if (!$BundlePath) { Write-Host 'Client bundle not supplied; skipped real bundle check.' }
    } finally {
        Pop-Location
    }
} finally {
    Remove-Item -LiteralPath $temporaryDirectory -Recurse -Force -ErrorAction SilentlyContinue
}
