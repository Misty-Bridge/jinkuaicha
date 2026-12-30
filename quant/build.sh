#!/usr/bin/env bash
# Separate CMake build trees keep the deployed service out of research projects.
set -euo pipefail
umask 077
ulimit -c 0
fail() { printf '%s\n' "$1" >&2; exit 2; }
usage="usage: bash quant/build.sh check|research NEW_DIRECTORY, or daily NEW_DIRECTORY ROSTER_SHA256"
[[ $# == 2 || $# == 3 ]] || fail "$usage"
profile=$1
case "$profile" in
  daily)
    [[ $# == 3 && "$3" =~ ^[a-f0-9]{64}$ && ! "$3" =~ ^0+$ ]] ||
      fail 'daily requires a separately reviewed roster SHA-256'
    roster=$3
    ;;
  check|research) [[ $# == 2 ]] || fail "$usage" ;;
  *) fail "$usage" ;;
esac
quant=$(cd -- "$(dirname -- "$0")" && pwd -P)
src="$quant/research"
repo=$(dirname -- "$quant")
backend="$repo/backend"
cal="$backend/calendar"
[[ -f "$cal/calendar_reader.hpp" && -f "$backend/ingest/qt.cpp" && -f "$src/model/model.cpp" ]] ||
  fail 'keep the backend and all research modules in the source checkout'
[[ -n "$2" && "$2" != */ && ! -e "$2" && ! -L "$2" ]] || fail 'choose a new build directory'
parent=$(cd -- "$(dirname -- "$2")" && pwd -P)
out="$parent/$(basename -- "$2")"
[[ "$out" != "$repo" && "$out" != "$repo"/* ]] || fail 'place builds outside the source checkout'
while IFS= read -r key; do
  case "$key" in
    PG*|JKC_*|C5_*|ML05_*|DATABASE_URL|REDIS_URL|SMTP_*|CPATH|CPLUS_INCLUDE_PATH|C_INCLUDE_PATH)
      unset "$key" ;;
  esac
done < <(compgen -e)
unset PYTHONPATH PYTHONHOME
export PYTHONDONTWRITEBYTECODE=1 PYTHONNOUSERSITE=1 OMP_NUM_THREADS=1 OPENBLAS_NUM_THREADS=1
eigen=()
if [[ -n "${EIGEN_INCLUDE:-}" ]]; then
  [[ "$EIGEN_INCLUDE" == /* && -f "$EIGEN_INCLUDE/Eigen/Dense" ]] || fail 'check EIGEN_INCLUDE'
  eigen=("-DML08_EIGEN=$EIGEN_INCLUDE")
fi
if [[ "$profile" != daily ]]; then
  python3 -I -B -c 'import sys; assert sys.version_info >= (3, 10)'
  if [[ "$profile" == research ]]; then
    python3 -I -B -c 'import numpy, scipy, pandas'
  fi
fi
mkdir -- "$out"

configure() {
  local module=$1
  shift
  dir="$out/${module//\//-}"
  printf '\nConfiguring %s\n' "$module"
  cmake -S "$src/$module" -B "$dir" -DCMAKE_BUILD_TYPE=Release "$@"
}
test_module() {
  configure "$@"
  cmake --build "$dir" --parallel 1
  ctest --test-dir "$dir" --no-tests=error -j 1 --output-on-failure
}
market=("-DJKC_BACKEND_DIR=$backend")
calendar=("-DML04_CALENDAR_DIR=$cal")
trusted=("-DML07_INDEX_DIR=$src/indices" "${calendar[@]}")

if [[ "$profile" == daily ]]; then
  # Compile only. No installation or live command is performed.
  configure funds/runtime -DBUILD_TESTING=OFF "${trusted[@]}"
  cmake --build "$dir" --parallel 1 --target fund-receipts fund-census
  configure indices/daily "${market[@]}" "${calendar[@]}"
  cmake --build "$dir" --parallel 1 --target index-daily index-deliver index-calendar-check index-h10
  configure service/daily -DC5_SCOPE=forward -DML05_READER=OFF \
    "-DML05_ROSTER_SHA256=$roster" "${calendar[@]}" "${eigen[@]}"
  cmake --build "$dir" --parallel 1 --target style-daily
  printf 'Built daily targets without starting a process.\n'
  exit 0
fi

if [[ "$profile" == check ]]; then
  test_module funds/runtime -DBUILD_TESTING=ON "${trusted[@]}"
  test_module indices/daily "${market[@]}" "${calendar[@]}"
  test_module service/reproduction -DC5_SCOPE=paper -DML05_READER=OFF "${eigen[@]}"
  test_module evaluation -DEVALUATION_REPLAY=OFF
else
  test_module funds -DML07_HTTP_ENABLED=OFF "${trusted[@]}"
  test_module indices/daily "${market[@]}" "${calendar[@]}"
  test_module indices/reproduction -DINDEX_TICKS=ON "${market[@]}"
  test_module indices/reproduction/availability "${market[@]}"
  test_module model/reproduction "${eigen[@]}"
  test_module model/residual_forest/reproduction
  test_module model/delayed_budget
  test_module service/reproduction -DC5_SCOPE=paper -DML05_READER=OFF \
    -DML05_ARCHIVED_METHODS=ON "${eigen[@]}"
  if [[ -n "${EIGEN_INCLUDE:-}" ]]; then eigen+=("-DEVAL_EIGEN=$EIGEN_INCLUDE"); fi
  test_module evaluation -DEVALUATION_REPLAY=ON "${eigen[@]}"
  test_module evaluation/ex21 -DVERIFY_STATISTICS=ON
  test_module evaluation/matching22 -DCHECK_ASSIGNMENT=ON
fi
printf 'Synthetic verification passed for %s.\n' "$profile"
