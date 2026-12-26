# Run from the repository root with isolated Rust and JKC_ZIG pointing to Zig 0.14.1.
param([ValidateSet('server','identity','accounts','modules','closing-test','bridge','shadow','transfer','smoke')][string]$Component='server')
$ErrorActionPreference = 'Stop'
if (!$env:JKC_ZIG -or !(Test-Path -LiteralPath $env:JKC_ZIG)) { throw 'Set JKC_ZIG' }
if (!$env:CARGO_TARGET_DIR) { throw 'Set CARGO_TARGET_DIR to an isolated build path' }
$tools = Join-Path $env:CARGO_TARGET_DIR 'cross-tools'
New-Item -ItemType Directory -Path $tools -Force | Out-Null
$cc = Join-Path $tools 'jkc-cc.exe'
$ar = Join-Path $tools 'jkc-ar.exe'
rustc --edition=2021 crates/server/tools/zig.rs -o $cc
if ($LASTEXITCODE) { throw 'adapter build failed' }
Copy-Item -LiteralPath $cc -Destination $ar -Force
$env:CC_x86_64_unknown_linux_gnu = $cc
$env:AR_x86_64_unknown_linux_gnu = $ar
$env:CARGO_TARGET_X86_64_UNKNOWN_LINUX_GNU_LINKER = $cc
$env:ZIG_GLOBAL_CACHE_DIR = Join-Path $tools 'zig-cache'
$env:CARGO_TARGET_X86_64_UNKNOWN_LINUX_GNU_RUSTFLAGS = "--remap-path-prefix=$env:USERPROFILE=/build --remap-path-prefix=$((Get-Location).Path)=/src -Cstrip=symbols"
$env:CARGO_BUILD_JOBS='1'
$target='x86_64-unknown-linux-gnu'
if ($Component -eq 'closing-test') {
  $events=cargo test --locked --release --target $target -p jkc-market --example closing_bridge --no-run --message-format=json
  if ($LASTEXITCODE) { throw 'closing test cross-build failed' }
  $artifacts=@($events | ForEach-Object { $_ | ConvertFrom-Json } | Where-Object {
    $_.reason -eq 'compiler-artifact' -and $_.target.name -eq 'closing_bridge' -and $_.profile.test -and $_.executable
  })
  if ($artifacts.Count -ne 1) { throw 'Expected one test harness' }
  $dir=Join-Path $env:CARGO_TARGET_DIR 'linux-artifacts/closing-test'
  New-Item -ItemType Directory -Path $dir -Force | Out-Null
  Copy-Item -LiteralPath $artifacts[0].executable -Destination "$dir/closing-bridge-test"
  Get-FileHash -LiteralPath "$dir/closing-bridge-test"
  return
}
$binary='jkc-server'
switch ($Component) {
  'server'   { $flags=@('-p','jkc-server') }
  'modules'  { $flags=@('-p','jkc-server','--no-default-features','--features','modules') }
  'accounts' { $flags=@('-p','jkc-server','--no-default-features','--features','accounts') }
  'identity' { $flags=@('-p','jkc-server','--no-default-features') }
  'shadow'   { $flags=@('-p','jkc-market','--example','public_shadow'); $binary='examples/public_shadow' }
  'bridge'   { $flags=@('-p','jkc-market','--example','closing_bridge'); $binary='examples/closing_bridge' }
  'transfer' { $flags=@('-p','jkc-identity','--bin','jkc-transfer'); $binary='jkc-transfer' }
  'smoke'    { $flags=@('--manifest-path','ops/smoke/Cargo.toml'); $binary='jkc-smoke' }
}
cargo build --release --locked --target $target @flags
if ($LASTEXITCODE) { throw 'cross-build failed' }
# Retain each variant separately. Cargo otherwise overwrites the same jkc-server path.
$dir=Join-Path $env:CARGO_TARGET_DIR "linux-artifacts/$Component"
New-Item -ItemType Directory -Path $dir -Force | Out-Null
Copy-Item -LiteralPath "$env:CARGO_TARGET_DIR/$target/release/$binary" -Destination $dir
Get-FileHash -LiteralPath (Join-Path $dir (Split-Path $binary -Leaf))
