#!/usr/bin/env bash
# Usage: ./day-image.sh YYYY-MM-DD /private/absolute/directory before|after
# Only one trusted local PG endpoint. Do not pass a DSN on the command line.
set -euo pipefail
umask 077
ulimit -c 0
[[ $# = 3 && $1 =~ ^20[0-9]{2}-[0-9]{2}-[0-9]{2}$ && ( $3 = before || $3 = after ) ]] || exit 2
[[ "$2" = /* && ! -L "$2" && -d "$2" && "$(realpath -e -- "$2")" = "$2" && "$(stat -c '%a:%u' -- "$2")" = "700:$EUID" ]] || exit 2
sqlroot="$(dirname "$(realpath -e -- "$0")")"
cd -- "$2"
name="$1.$3.json"
[[ ! -e "$name" && ! -L "$name" ]]
work="$(mktemp .day-image.XXXXXXXX)"
trap 'rm -f -- "$work"' EXIT
PGAPPNAME=jkc_day_image PGCONNECT_TIMEOUT=3 timeout 9s psql -XAtqw -v ON_ERROR_STOP=1 -v "day=$1" -f "$sqlroot/day-image.sql" > "$work" 2>/dev/null || {
  echo 'image query refused' >&2
  exit 2
}
[[ $(wc -l < "$work") -eq 1 && $(stat -c %s "$work") -gt 200 && $(stat -c %s "$work") -le 33554432 ]] || exit 2
chmod 0400 -- "$work"
sync "$work"
ln -- "$work" "$name"
sync .
sha256sum -- "$name"
