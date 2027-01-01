# Classic account connection overlay

Use Node 24, Python 3.11+ and the repository's pinned web dependencies.
Run from the repository root. Set PYTHON to the Python executable if necessary.
No hosting credentials, account data or previous provider SDK are required.

    npm ci --prefix web --ignore-scripts
    node backend/identity/classic/test.mjs
    node backend/identity/classic/build.mjs --gateway-only out-edge

The gateway-only build produces a Pages module and a route allowlist for the
two existing HTTPS origins. It uses the repository's same-origin session
proxy and a fixed upstream. The test substitutes a local mock for all fetches.
The capability endpoint follows the service heartbeat. Administrator actions
are disabled. The browser receives a session binding, never a bearer token.

For a full nine-file overlay, supply your own matching classic source tree.
Only classic.html and js/{auth,account,admin,favorites-sync,settings-sync}.js
are read, with exact input hashes in patch.py. Do not supply old credentials.
The historical js/supabase.js filename now identifies a first-party adapter.
The old SDK reference is matched for removal and is never downloaded.

    node backend/identity/classic/build.mjs /path/to/legacy/source out-overlay

Outputs must be new directories. Files must match expected.json. Overlay only
the nine verified paths onto a separately approved static site. This directory
does not contain the legacy UI, unchanged assets, secrets, hosting configuration
or a deploy command. Keep the previous writer disabled after new account writes
begin. Never route failed writes back to the previous account service.

## Account routing

The adapter makes an anonymous capability request before starting a session.
If the same-origin gateway is unavailable it can select the fixed HTTPS
[account edge](../edge/README.md). A 401, 403 or 429 stops selection.
Each operation is submitted once. The session stays on its original route.
Changing routes requires signing in again. No session cookie is copied.
The gateway marks invalid capability replies as 503 and returns a diagnostic
category without the upstream body. The worker supports the 2025-01-01
Pages compatibility date.

## Dedicated account origin

Only the account gateway uses the exact HTTPS host fixed in outer.ts.
The browser fallback, market host and session route remain separate. The
gateway never follows a service redirect, copies an upstream error body,
or sends application credentials to an alternate host. A failed write is
not replayed. Read-only administrator rows omit email addresses.
