#!/usr/bin/env bash
# Validate a local release without loading or executing its ELF files.
set -euo pipefail
export LC_ALL=C
die() { printf '%s\n' "$1" >&2; exit 2; }
[[ $# == 3 && "$3" =~ ^[0-9a-f]{64}$ ]] ||
    die 'usage: bash ops/cpp/check-release.sh ROLE DIRECTORY TRUSTED_SHA256SUMS_DIGEST'
[[ -d "$2" && ! -L "$2" ]] || die 'expected a release directory'
cd -- "$2"
expected=(ROLE LICENSE ELF.txt nlohmann-json.txt)
case "$1" in
    market|identity|modules) expected+=(cpp-httplib.txt jkc_server jkc_probe) ;;
    worker) expected+=(gumbo.txt Apache-2.0 jkc_worker) ;;
    calendar) expected+=(gumbo.txt Apache-2.0 jkc_calendar) ;;
    archive) expected+=(jkc_archive) ;;
    mail) expected+=(jkc_mail) ;;
    identity-import) expected+=(jkc_identity_import) ;;
    *) die 'unknown role' ;;
esac
shopt -s nullglob dotglob
items=(*)
[[ ${#items[@]} == $(( ${#expected[@]} + 1 )) ]] || die 'unexpected release contents'
for item in SHA256SUMS "${expected[@]}"; do
    [[ -f "$item" && -s "$item" && ! -L "$item" ]] || die 'expected plain files only'
done
printf '%s  SHA256SUMS\n' "$3" | sha256sum --check --status || die 'manifest does not match trusted digest'
sha256sum "${expected[@]}" | cmp -s - SHA256SUMS || die 'payload or inventory mismatch'
printf '%s\n' "$1" | cmp -s - ROLE || die 'role mismatch'
for bin in jkc_*; do
    [[ -x "$bin" ]] || die 'not executable'
    readelf -Wh "$bin" | grep -Eq 'Machine:.*X86-64' || die 'expected x86-64 ELF'
    required=$(readelf -WV "$bin" | grep -oE 'GLIBC_[0-9.]+' | cut -d_ -f2 | sort -V | tail -1)
    host=$(getconf GNU_LIBC_VERSION | cut -d' ' -f2)
    [[ -n "$required" && -n "$host" && "$(printf '%s\n%s\n' "$host" "$required" | sort -V | head -1)" == "$required" ]] ||
        die 'glibc too old'
done
printf 'Verified %s inventory, role, SHA-256, ELF architecture and glibc floor. Inspect ELF.txt for other dependencies.\n' "$1"
