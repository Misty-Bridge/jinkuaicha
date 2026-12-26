#!/usr/bin/env bash
set -euo pipefail
set +x
[[ $# == 0 ]] || exit 2
exec </dev/null
ulimit -c 0
fixture() {
  [[ $# == 0 && -p /dev/stdout ]] || return 1
  printf '%s\n' 'synthetic-only'
}
consume() {
  [[ $# == 0 && -p /dev/stdin && ! -t 0 ]] || return 1
  local item extra
  IFS= read -r item || return 1
  [[ $item == synthetic-only ]] || return 1
  if IFS= read -r extra || [[ -n $extra ]]; then return 1; fi
}
fixture | consume
if fixture | consume unexpected; then exit 1; fi
if { fixture; fixture; } | consume; then exit 1; fi
if printf '' | consume; then exit 1; fi
printf '%s\n' 'Synthetic pipe checks passed'
