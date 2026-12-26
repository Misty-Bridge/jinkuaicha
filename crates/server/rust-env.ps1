# Dot-source in the current shell. Does not write user or system settings.
$base="$env:LOCALAPPDATA\jkc-rust"
$env:CARGO_HOME="$base\cargo"
$env:RUSTUP_HOME="$base\rustup"
$env:Path="$env:CARGO_HOME\bin;$env:Path"
$env:CARGO_TARGET_DIR="$base\target"

$env:CARGO_BUILD_JOBS = '2'
