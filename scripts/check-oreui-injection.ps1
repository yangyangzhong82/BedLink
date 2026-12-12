$BundlePath = $args[0]
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$clang = Get-Command clang++ -CommandType Application -ErrorAction Stop | Select-Object -First 1
$node = Get-Command node -CommandType Application -ErrorAction Stop | Select-Object -First 1
$temporaryDirectory = Join-Path ([System.IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
$executable = Join-Path $temporaryDirectory 'oreui-injection-check.exe'

New-Item -ItemType Directory -Path $temporaryDirectory | Out-Null
try {
    Push-Location $root
    try {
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

        $pageScript = Get-Content -LiteralPath (Join-Path $root 'src\ui\LobbyPage.js') -Raw
        $pageScript = $pageScript.Replace('__BEDLINK_OPTIONS__', '{"path":"/hbui/test/","labels":{}}')
        $pageScriptPath = Join-Path $temporaryDirectory 'page-script.js'
        Set-Content -LiteralPath $pageScriptPath -Value $pageScript -Encoding utf8
        & $node.Source --check $pageScriptPath
        if ($LASTEXITCODE -ne 0) { throw 'The embedded BedLink UI script did not parse.' }
    } finally {
        Pop-Location
    }
} finally {
    Remove-Item -LiteralPath $temporaryDirectory -Recurse -Force -ErrorAction SilentlyContinue
}
