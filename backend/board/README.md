# Previous session public board and detail reader

Ubuntu 22.04 amd64. Verify SHA256SUMS. Only the original service writes. No automatic installation, upstream headers, user traffic copy, account access, mailbox or credential handling. The chart reader remains separate. The executable connects only to local Unix peer PostgreSQL and the publisher on 127.0.0.1 port 8000. It listens on 127.0.0.1 port 18191. The old publisher must remain in service for publication metadata and fallback. No change to calendars or old tables.

## Setup by authorized operator

Check private path ownership, unused dedicated role and free port. Run grant.sql once in the market database via psql -X -v ON_ERROR_STOP=1. Stop on mismatch. Install the binary as root owned 0755 under /opt/jkc-board. The example unit obtains PGDATABASE and the variables below from /etc/jkc-board.conf mode 0600. Do not pass other PG variables. Set PGHOST to the local absolute socket directory and PGPORT to the actual value as needed. Requires a dedicated jkc_board_reader peer account. No Redis permissions or authentication supplied to this process.

Two distinct modes require separate acceptance.

1. The authorized site operator obtains the raw previous-session rt:close:YYYYMMDD and rt:close_meta:YYYYMMDD by one atomic MGET under the existing approved read-only procedure. Retain the two exact byte strings in immutable private storage on site. No decode/re-serialization. Verify day, valid TTL, market metadata, fingerprints and representative reads. Supply a non-writable private directory JKC_BOARD_DIR containing close.json and meta.json readable only by the authorized service. Supply JKC_BOARD_CLOSE_SHA and JKC_BOARD_META_SHA as their lowercase SHA256 digests. No secrets. Where both files fit local systemd credential limits, LoadCredential and Environment=JKC_BOARD_DIR=%d are suitable. Larger files require a dedicated read-only private directory accessible by the service group. Never publish the files or upload responses.
2. Only after separately observing both keys gone and reconciling the original no-batch state, set JKC_BOARD_ARCHIVE_ONLY=1 and omit the three variables above. Do not assume expiry or run both modes.

GET /ready checks the calendar and original publisher batch. Every response requires the existing local anonymous publisher's fixed detail metadata for 165512 to agree on closing phase, latest trading day, batch and source time. No client input goes to that service. All board and detail values come from real PG and any matching immutable close; no invented quote. A changed or absent expected batch, wrong calendar, changed role, malformed packet or query failure cannot answer a request. The service independently checks the daily PG mask from 2026-12-31 through the current Beijing date against the verified calendar. It will stop serving before 09:30 on an opening day, and rejects same-day live markets. This is not authorization for live or estimate requests. Do not replace the signed calendar rules in the full market service.

## Admission and rollback

Start only on loopback. Verify the actual ELF, no user scope, no swap or limit events, dual Origin headers, noncookie anonymous GET, no OPTIONS forwarding, and identical top-level fields, codes, rows and all metadata except actual query generation clocks. Test both lists and single details. Do not install public routing on disagreement. Use existing HTTPS-only anonymous map guards, exact raw URI and HTTP 503/502/504/500, connection and timeout fallback to port 8000. All other requests remain untouched. Header X-JKC-Read is board-1. Restore the previous route first, verify the working chart and old endpoints, then stop this service. Only for this new dedicated role with no sessions apply revoke.sql. Keep the original evidence.

## Independent build

From the repository root with CMake 3.22+, C++20, libpq, OpenSSL, nlohmann_json
and cpp-httplib available via pkg-config:

    cmake -S backend/board -B out/board -DCMAKE_BUILD_TYPE=Release
    cmake --build out/board --target jkc_board
    strip -o out/jkc_board out/board/jkc_board

This transitional reader is intentionally outside the normal server build.
The systemd unit is an example only. Supply your own deployment manifest and
gateway configuration. Do not commit configuration or captured responses.
