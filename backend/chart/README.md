# Read-only history service

Build separately from the repository root with CMake 3.22+, C++20, libpq,
nlohmann_json and cpp-httplib available through pkg-config.

    cmake -S backend/chart -B out/chart -DCMAKE_BUILD_TYPE=Release
    cmake --build out/chart --target jkc_chart

For the local smoke test use an isolated Linux network namespace, PostgreSQL 14
tools on PATH and JKC_PG14 pointing to their directory. Run the test from the
module directory. It uses a disposable Unix socket database.

    export CHART="$PWD/out/chart/jkc_chart" JKC_BACKEND="$PWD/backend"
    (cd backend/chart && unshare --net bash -c 'ip link set lo up && python3 -IB smoke.py')

This component is opt-in. Packaging and installation are separate operations.
Create and independently verify the release manifest before installation.
A proxy must route only anonymous GET requests on the specified paths.
Keep the original endpoint for all other requests, preflight and rollback.

Local-only Linux amd64 Ubuntu 22.04 / PostgreSQL 14 peer. Verify SHA256SUMS before installing. Create a fresh locked OS identity jkc_chart_reader with matching group, no login shell and no supplementary groups. Confirm a free 127.0.0.1:18192 and role absence. Use grant.sql once via psql -X -v ON_ERROR_STOP=1 as the existing DBA on the market database. No schema changes. Do not change PUBLIC. Refuse setup if schema public permits CREATE, peer does not work or the names are occupied. Install jkc_chart as root-owned 0755 under /opt/jkc-chart. Unit uses /etc/jkc-chart.conf root 0600 containing only PGDATABASE=the_market_database_name. No secrets. Start only with Owner approval, first on loopback. Exit 2 rejects startup. GET /ready checks a real query. No remote connectivity. GET /api/v1/funds/NNNNNN/chart?days=7 or 30,90,180,365. Compare against the original service before routing any traffic. HTTP 503 means unavailable. Rollback by first restoring the original proxy and checking health, then stopping reader, verifying dedicated role and no sessions, and applying revoke.sql only for this fresh role. Keep evidence. No automatic cutover.
