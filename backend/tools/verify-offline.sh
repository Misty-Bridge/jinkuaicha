#!/usr/bin/env bash
# Build and exercise disposable services only. No network package installation.
set -euo pipefail
ulimit -c 0
root="$(cd -- "$(dirname -- "$0")/.." && pwd -P)"
cd "$root"
profile=${1:-all}
case "$profile" in
    all) profiles=(full market identity) ;;
    full|market|identity) profiles=("$profile") ;;
    *) echo 'usage: bash tools/verify-offline.sh [all|full|market|identity]' >&2; exit 2 ;;
esac
if (( $# > 1 )); then echo 'unexpected argument' >&2; exit 2; fi

# Inherit build dependencies, never application or database configuration.
while IFS= read -r name; do
    case "$name" in
        JKC_PG14|JKC_REDIS_BIN|JKC_REDIS_LIB|JKC_BUILD_JOBS) ;;
        PG*|JKC_*|DATABASE_URL|REDIS_URL|SMTP_*) unset "$name" ;;
    esac
done < <(compgen -e)
export PYTHONDONTWRITEBYTECODE=1
for program in cmake ctest c++ pkg-config python3 psql flock timeout realpath; do
    command -v "$program" >/dev/null || { echo "missing $program" >&2; exit 2; }
done
if [[ -z "${JKC_PG14:-}" ]]; then
    if [[ -x /usr/lib/postgresql/14/bin/postgres ]]; then
        JKC_PG14=/usr/lib/postgresql/14/bin
    else
        JKC_PG14="$(pg_config --bindir)"
    fi
fi
if [[ -z "${JKC_REDIS_BIN:-}" ]]; then
    command -v redis-server >/dev/null || { echo 'set JKC_REDIS_BIN' >&2; exit 2; }
    JKC_REDIS_BIN="$(dirname "$(command -v redis-server)")"
fi
JKC_PG14="$(realpath "$JKC_PG14")"
JKC_REDIS_BIN="$(realpath "$JKC_REDIS_BIN")"
export JKC_PG14 JKC_REDIS_BIN
export PATH="$JKC_PG14:$PATH"
if [[ ! -x "$JKC_PG14/postgres" || ! -x "$JKC_PG14/initdb" || ! -x "$JKC_PG14/pg_ctl" ||
      "$("$JKC_PG14/postgres" --version)" != *" 14."* || ! -x "$JKC_REDIS_BIN/redis-server" ]]; then
    echo 'PostgreSQL 14 server tools and a local Redis server are required' >&2
    exit 2
fi
jobs=${JKC_BUILD_JOBS:-1}
[[ "$jobs" =~ ^[1-4]$ ]] || { echo 'JKC_BUILD_JOBS must be 1 to 4' >&2; exit 2; }
parent="$(realpath "${TMPDIR:-/tmp}")"
workspace="$(mktemp -d "$parent/jkc-verify.XXXXXXXX")"
cleanup() {
    if [[ "$workspace" == "$parent"/jkc-verify.???????? && -d "$workspace" &&
          -O "$workspace" && ! -L "$workspace" && "$(realpath "$workspace")" == "$workspace" ]]; then
        rm -rf -- "$workspace"
    fi
}
trap cleanup EXIT
# A privileged runner drops privileges for isolated PG/HTTP child processes.
if (( EUID == 0 )); then chmod 0711 "$workspace"; fi
# Concurrent builds may proceed independently. Serialize loopback suites in
# this checkout without creating any persistent lock files or changing sysctls.
exec 9< "$root/tests"
for current in "${profiles[@]}"; do
    build="$workspace/$current"
    printf '\nBuilding %s\n' "$current"
    calendar=()
    if [[ "$current" == full ]]; then
        calendar=(-DJKC_CALENDAR_SYNC=ON -DJKC_CALENDAR_PRIVATE_TESTS=ON)
    fi
    cmake -S "$root" -B "$build" "${calendar[@]}" -DCMAKE_BUILD_TYPE=Release \
        -DJKC_SERVER_PROFILE="$current" -DBUILD_TESTING=ON \
        -DJKC_ARCHIVE_ONLY=OFF -DJKC_TEST_PRIVATE_SERVICES=ON \
        -DJKC_IDENTITY=ON -DJKC_INGEST=ON
    cmake --build "$build" --parallel "$jobs"
    flock -x -w 600 9
    ctest --test-dir "$build" --no-tests=error --output-on-failure -j1
    if [[ "$current" == market ]]; then
        python3 -I -B tools/verify-market-read.py "$build/jkc_server"
        python3 -I -B tools/verify-market-calendar.py "$build/jkc_server"
    fi
    if [[ "$current" == full ]]; then
        # Never run an enabled fetch in the offline verifier.
        status=0
        report=$("$build/ingest/exchange-calendar/jkc_calendar" --cycle) || status=$?
        [[ "$status" == 2 && "$report" == '{"state":"disabled"}' ]] || {
            echo 'calendar must be disabled by default' >&2
            exit 1
        }
        echo 'PASS calendar disabled by default'
        BUILD="$build" bash ingest/tests/local.sh
    fi
    if [[ "$current" != market ]]; then
        bash identity/tests/flows.sh "$build/identity/jkc_identity_test"
        JKC_TEST_PNG=1 bash identity/tests/migration.sh "$build/identity/jkc_identity_import"
    fi
    flock -u 9
    printf 'Verified %s\n' "$current"
done
