# Dedicated loopback fixture. Requires 02's Rust toolchain and Python psycopg2.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$PostgresNative)
$ErrorActionPreference = 'Stop'
$work = Join-Path ([System.IO.Path]::GetTempPath()) ("jkc-identity-" + [guid]::NewGuid().ToString("N"))
if ($work -match '[^\x00-\x7f]') { throw 'Set TEMP to an ASCII path for initdb' }
if ([System.Net.NetworkInformation.IPGlobalProperties]::GetIPGlobalProperties().GetActiveTcpListeners().Port -contains 55433) {
    throw 'Dedicated port 55433 is in use'
}
$native = Join-Path $work 'native'
$data = Join-Path $work 'synthetic'
New-Item -ItemType Directory -Path $work | Out-Null
Copy-Item -LiteralPath $PostgresNative -Destination $native -Recurse
$bin = Join-Path $native 'bin'
$ctl = Join-Path $bin 'pg_ctl.exe'
& (Join-Path $bin 'initdb.exe') -D $data -U postgres -A trust --no-locale -E UTF8
if ($LASTEXITCODE) { throw 'Fixture initialization failed' }
& $ctl -D $data -l (Join-Path $work 'fixture.log') -o '-h 127.0.0.1 -p 55433' -w start
if ($LASTEXITCODE) { throw 'Fixture startup failed' }
Push-Location $PSScriptRoot
try {
    'import psycopg2; c=psycopg2.connect(host="127.0.0.1",port=55433,user="postgres",dbname="postgres"); c.autocommit=True; c.cursor().execute("CREATE DATABASE jkc_identity_test"); c.close()' | python -
    if ($LASTEXITCODE) { throw 'Requires Python with psycopg2' }
    cargo test -p jkc-identity -- --include-ignored --test-threads=1
    if ($LASTEXITCODE) { throw 'Identity tests failed' }
} finally {
    Pop-Location
    & $ctl -D $data -m fast -w stop
    if ($LASTEXITCODE) { throw 'Fixture failed to stop' }
    Write-Output "Stopped synthetic cluster at $work"
}
