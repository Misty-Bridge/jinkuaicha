# Run from the repository root with isolated Rust and JKC_ZIG pointing to Zig 0.14.1.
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
cargo build --release --locked --target x86_64-unknown-linux-gnu -p jkc-server -p jkc-identity --bins
if ($LASTEXITCODE) { throw 'cross-build failed' }
Get-FileHash "$env:CARGO_TARGET_DIR/x86_64-unknown-linux-gnu/release/jkc-server","$env:CARGO_TARGET_DIR/x86_64-unknown-linux-gnu/release/jkc-transfer"
