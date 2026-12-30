#!/usr/bin/env bash
# Materialize one C++ role into a new local directory. Never starts a service.
set -euo pipefail
export LC_ALL=C
umask 022
ulimit -c 0
die() { printf '%s\n' "$1" >&2; exit 2; }
[[ $# == 2 ]] || die 'usage: bash ops/cpp/make-release.sh ROLE NEW_DIRECTORY'
root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
role=$1
case "$role" in
    market|identity) profile=$role; program=jkc_server; subdir=backend ;;
    modules) profile=full; program=jkc_server; subdir=backend ;;
    worker) profile=full; program=jkc_worker; subdir=backend/ingest ;;
    calendar) profile=full; program=jkc_calendar; subdir=backend/ingest/exchange-calendar ;;
    archive) profile=market; program=jkc_archive; subdir=backend ;;
    identity-import) profile=identity; program=jkc_identity_import; subdir=backend/identity ;;
    mail) profile=identity; program=jkc_mail; subdir=backend/identity ;;
    *) die 'choose market, identity, modules, worker, calendar, archive, identity-import or mail' ;;
esac
[[ -n "$2" && "$2" != */ ]] || die 'provide a new output directory without trailing slash'
parent=$(cd -- "$(dirname -- "$2")" && pwd -P)
output="$parent/$(basename -- "$2")"
[[ ! -e "$output" && ! -L "$output" ]] || die 'destination must not exist'
[[ "$parent/" != "$root/"* ]] || die 'keep releases outside the source tree'
for tool in cmake strip readelf sha256sum install; do
    command -v "$tool" >/dev/null || die "missing $tool"
done
# Include the license texts from the same distribution as the linked libraries.
# A cross build may supply a staging directory with the same /usr/share layout.
notices=${JKC_NOTICE_ROOT:-/usr/share}
[[ "$notices" = /* && -d "$notices" ]] || die 'expected an absolute package notice root'
extras=(nlohmann-json.txt)
licenses=(doc/nlohmann-json3-dev/copyright)
case "$role" in
    market|identity|modules)
        extras+=(cpp-httplib.txt)
        licenses+=(doc/libcpp-httplib-dev/copyright)
        ;;
    worker|calendar)
        extras+=(gumbo.txt Apache-2.0)
        licenses+=(doc/libgumbo-dev/copyright common-licenses/Apache-2.0)
        ;;
esac
for rel in "${licenses[@]}"; do
    [[ -f "$notices/$rel" && -s "$notices/$rel" ]] || die "missing package notice $rel"
done
while IFS= read -r name; do
    case "$name" in PG*|JKC_*|DATABASE_URL|REDIS_URL|SMTP_*) unset "$name" ;; esac
done < <(compgen -e)

work=$(mktemp -d "$parent/.jkc-build.XXXXXXXX")
cleanup() {
    if [[ "$work" == "$parent"/.jkc-build.???????? && -O "$work" &&
          ! -L "$work" && "$(realpath "$work")" == "$work" ]]; then
        rm -rf -- "$work"
    fi
}
trap cleanup EXIT
opts=(-DJKC_ARCHIVE_ONLY=OFF -DJKC_IDENTITY=ON -DJKC_INGEST=OFF)
case "$role" in
    archive) opts=(-DJKC_ARCHIVE_ONLY=ON) ;;
    worker|calendar) opts=(-DJKC_INGEST=ON -DJKC_IDENTITY=OFF -DJKC_CALENDAR_SYNC=ON) ;;
esac
targets=("$program")
if [[ "$program" == jkc_server ]]; then targets+=(jkc_probe); fi
cmake -S "$root" -B "$work/build" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
    "-DJKC_SERVER_PROFILE=$profile" "${opts[@]}"
cmake --build "$work/build" --parallel 1 --target "${targets[@]}"
mkdir "$work/release"
cd "$work/release"
printf '%s\n' "$role" > ROLE
install -m 0644 "$root/LICENSE" LICENSE
for idx in "${!extras[@]}"; do
    install -m 0644 "$notices/${licenses[idx]}" "${extras[idx]}"
done
for bin in "${targets[@]}"; do
    src="$work/build/$subdir/$bin"
    if [[ "$bin" == jkc_probe ]]; then src="$work/build/$bin"; fi
    case "$role" in
        worker|calendar|archive) install -m 0755 "$src" "$bin" ;;
        *) strip --strip-unneeded -o "$bin" "$src"; chmod 0755 "$bin" ;;
    esac
    {
        printf '%s\n' "$bin"
        readelf -Wh "$bin" | grep -E 'Class:|Machine:'
        readelf -Wd "$bin" | awk '/NEEDED/ {print $NF}' | sort
        readelf -WV "$bin" | grep -oE '(GLIBCXX|GLIBC|CXXABI)_[0-9.]+' | sort -Vu
    } >> ELF.txt
done
sha256sum ROLE LICENSE ELF.txt "${extras[@]}" "${targets[@]}" > SHA256SUMS
sha256sum --strict -c SHA256SUMS
hash=$(sha256sum SHA256SUMS)
cd "$parent"
mv -nT -- "$work/release" "$output"
[[ ! -e "$work/release" ]] || die 'output appeared during build'
printf 'Built %s. SHA256SUMS digest %s\n' "$role" "${hash%% *}"
