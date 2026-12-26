# Dedicated loopback fixture. Requires 02's Rust toolchain and native PostgreSQL binaries.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$PostgresNative, [switch]$Cloud)
$ErrorActionPreference = 'Stop'
$work = Join-Path ([System.IO.Path]::GetTempPath()) ("jkc-identity-" + [guid]::NewGuid().ToString("N"))
if ($work -match '[^\x00-\x7f]') { throw 'Set TEMP to an ASCII path for initdb' }
if ([System.Net.NetworkInformation.IPGlobalProperties]::GetIPGlobalProperties().GetActiveTcpListeners().Port -contains 55433) {
    throw 'Dedicated port 55433 is in use'
}
$native = Join-Path $work 'native'
$data = Join-Path $work 'synthetic'
New-Item -ItemType Directory -Path $work | Out-Null
$testArgs = @('--include-ignored','--test-threads=1')
if ($Cloud) {
    $cloudDir = Join-Path $work 'cloud'
    New-Item -ItemType Directory -Path $cloudDir | Out-Null
    foreach ($file in @('package.json','package-lock.json','adapters.ts','start.ts','adapters.test.ts')) {
        Copy-Item -LiteralPath (Join-Path "$PSScriptRoot/cloud" $file) -Destination $cloudDir
    }
    npm ci --prefix $cloudDir --offline --ignore-scripts --no-audit --no-fund
    if ($LASTEXITCODE) { throw 'Offline SDK cache unavailable' }
    node --test "$cloudDir/adapters.test.ts"
    if ($LASTEXITCODE) { throw 'Offline SDK tests failed' }
} else {
    $testArgs += @('--skip','sdk_pipe')
}

Copy-Item -LiteralPath $PostgresNative -Destination $native -Recurse
$bin = Join-Path $native 'bin'
$ctl = Join-Path $bin 'pg_ctl.exe'
& (Join-Path $bin 'initdb.exe') -D $data -U postgres -A trust --no-locale -E UTF8
if ($LASTEXITCODE) { throw 'Fixture initialization failed' }
# Bootstrap before opening any listener. Standalone PostgreSQL is bundled with initdb.
'CREATE DATABASE jkc_identity_test;' | & (Join-Path $bin 'postgres.exe') --single -D $data postgres | Out-Null
if ($LASTEXITCODE) { throw 'Standalone database initialization failed' }
& $ctl -D $data -l (Join-Path $work 'fixture.log') -o '-h 127.0.0.1 -p 55433' -w start
if ($LASTEXITCODE) { throw 'Fixture startup failed' }
$previousNodePath = $env:NODE_PATH
Push-Location $PSScriptRoot
try {
    if ($Cloud) { $env:NODE_PATH = Join-Path $cloudDir 'node_modules' }
    cargo test --locked --offline -p jkc-identity -- @testArgs
    if ($LASTEXITCODE) { throw 'Identity tests failed' }
} finally {
    $env:NODE_PATH = $previousNodePath
    Pop-Location
    & $ctl -D $data -m fast -w stop
    if ($LASTEXITCODE) { throw 'Fixture failed to stop' }
    Write-Output "Stopped synthetic cluster at $work"
}
