# Manifest acquisition implementation

## Runtime contract

The six-step plan remains in `ManifestAutoUpdater.md`. Its unchecked items include
provider capability and live scenarios that module tests cannot prove.

- `ManifestFetch::Acquisition` owns two joinable workers, a 64-job queue, and at
  most 256 request records. Exact depot/GID jobs share completion events. Demand
  promotes queued prefetch. HTTP, disk work, and publication never run in the
  demand hook. HTTP uses asynchronous WinHTTP, total deadlines, cancellation,
  bounded bodies, and same-origin redirects.
- `ManifestIdentity` validates ordered payload/metadata/signature sections,
  canonical varints, depot/GID identity, section bounds, and the exact terminal
  boundary. Metadata uses the generated protobuf parser after wire validation.
  Python uses matching limits and wire rules. Steam keeps its normal validation.
- Root-cache publication uses exclusive process-unique staging files, flush,
  validation, and atomic replacement. Other cache directories are read sources.
- Hubcap reservations live under account SHA-256 identities. The hash input is
  UTF-8 provider name, NUL, and key. Both processes lock byte zero of
  `provider_usage.lock`; process death releases the OS lock. Reservation records
  persist uncertain charges and completion sequence. A usage probe clears only
  reservations completed before it began. Probes allocate persistent sequence
  numbers; an older response cannot overwrite a newer usage observation.
- Ryuu uses miniz 3.0.2, commit `293d4db1b7d0ffee9756d035b9ac6f7431ef8492`, with
  writer/deflate/stdio APIs disabled. JSON parsing uses nlohmann/json 3.11.3,
  commit `9cca280a4d0ccf0c08f47a99aa71d1b0e52f8d03`. Both use MIT licenses.
  OSV queries for these commits returned no advisory records on 2026-10-29.
  This is a bounded advisory check, not proof of absence of vulnerabilities.
- Free Sources (`sources = ["free"]`) is one sequential chain:
  `luatools -> manifestdex -> steamrun -> wudrm`, stopping at the first manifest
  that passes `ManifestIdentity::Matches`. Request-code legs are two requests
  (code mirror, then `IContentServerDirectoryService` host +
  `/depot/<depot>/manifest/<gid>/5/<code>`), and `UnpackCdn` accepts only a
  single unbounded-safe member whose identity matches the request. No depot key
  is used; filename maps may stay encrypted for Steam to resolve.
- New installs opt in. Explicit old archive settings retain their enable state
  through migration. Provider order and custom URL tokens remain meaningful.

## Live proof on 2026-10-29

User selected Katana ZERO, app `460950`. Supported Steam client SHA-256:
`253e0a11a4415b38c78a42f7bdd6ecc426455f06c1ba6453a48090df3142dbbc`.

Public Windows depot `460951` requests GID `7302141199497370222`.
LuaTools returned 14,310 bytes; both validators accepted the exact identity.

### Fresh local acquisition

With the manifest in a configured local source and root-cache entry absent,
the demand hook published before Steam's original call. Frida observed result 1,
137 ms total first-call time, then result 1 on the second caller. Steam downloaded
246 chunks, verified 216 MiB, and committed build `3889288` with one mounted depot.
The installed ACF recorded 152,736,384 downloaded bytes and 227,260,007 staged
bytes. LumaCore did not write that ACF.

Evidence `ev_4fa9aba9d585ffd481e453d7626ec708ea18850ebb31a36ac1b6e4be9e2bbae8`.
The first instrumentation attempt found the installed detour, not the original
prologue; the second attached to that known detour. The initial fixed-length
branch read included bytes past the empty string. Follow-up
`ev_cfef88a53e0d45a2bb1b4337bd8079a0491a858818661b0d031b1a1c44679500`
confirmed the sixth argument points to an empty NUL-terminated branch string.

### Late publication

A loopback stub delayed the exact response eight seconds with a 100 ms preseed
budget. Steam returned result 3 and logged a denied manifest-code request followed
by `Failed downloading 1 manifests (No connection)`. The worker published at
22:37:08.975. No automatic retry occurred before explicit validation at 22:42:09.
That retry acquired result 1 and completed verification at 22:42:12.

Evidence `ev_3467f9347964096671a92467ec7f10181ee916cd154ae79d6a331d4c14b66051`.
This disproves relying on Steam's logged 30-second delay as an automatic retry.

### Automatic recovery

With the corrected recovery adapter, a fresh run at 23:17:39 returned result 3
after a 100 ms preseed budget and an eight-second loopback delay. The companion
resumed the exact app at 23:17:50 without another operator action. Frida observed
result 1 after 2 ms; Steam completed validation at 23:17:53. Script delivery used
`/luma-manifest-retry.js` in the patched shared-context document, with
`retry_debug_delivery = false`. The existing DevTools port was used for observing
the test, not for delivering the recovery script.

Evidence `ev_c7ae28f4ed623b14ae7c5a22e4c2971d52d79dada612a87e0ab3347b741e27d0`.
Validation failures can leave `completed=true`, `update_result=0`, and a stale
completion timestamp in the UI row. The adapter uses native result 3 as its
failure evidence and rejects a completion newer than that failure. Unit checks
cover paused/active/completed exclusions and one-shot resume. Live user-pause and
pending-result-22 recovery remain unverified.

The companion's acknowledgment arrived before the next status poll, but the
result-1 event erased its record first. The status ordering was corrected to
retain successful issued requests until acknowledgment can be consumed. This
report distinguishes the observed automatic recovery from that later status fix.

Follow-up review moved critical hook outcomes into reserved per-job atomic state,
independent of lossy telemetry. Early preparation now writes the companion HTML
before network bootstrap and before webhelper interception starts. A readiness
marker reports missing delivery. These fixes have isolated contract checks; the
recorded live recovery above predates them.

Raw evidence exports:

- `C:\Users\mallusrgreat\AppData\Local\Temp\opencode\lumacore-live-manifest-20261029.json`
- `C:\Users\mallusrgreat\AppData\Local\Temp\opencode\lumacore-late-manifest-20261029.json`
- `C:\Users\mallusrgreat\AppData\Local\Temp\opencode\lumacore-automatic-recovery-20261029.json`

## Isolated checks

Configure with `-DLUMACORE_MANIFEST_TESTS=ON`. Build `ManifestContracts`, then run
it with a new temporary directory. `source/tests/http_fixture.py` wraps it with
loopback HTTP fixtures for trickling-body deadlines, body caps, and redirect rules.
The native checks cover full uint64 identity, truncation, wrong IDs, manifests
above 8 MiB, ZIP traversal/duplicate/CRC rejection, Unicode local promotion,
corrupt-cache recovery, concurrent publication, shared acquisition, independent
caller waits, provider fallback, quota lock contention, and cancel/join.

In SFF run its venv Python with
`-m unittest discover -s tests -p test_manifest_contracts.py -v`.
Checks cover matching identity rules, ZIP rejection, concurrent Unicode writes,
DPAPI and private ACLs, configuration preservation, hidden-setting log redaction,
two-process quota reservations, unresolved-charge reconciliation, and trickled
HTTP header deadlines. They spend no production provider quota.
Python HTTP uses an owned persistent event loop and at most four in-flight DNS
lookups. Stalled DNS cannot extend a caller's deadline or queue unbounded resolver
work. OS resolution can finish after that caller has cancelled.

`ManifestLuaPolicy` runs the real Lua bindings and loader against temporary Lua
files. It verifies full-width explicit pins, clearing an existing pin, reloading
an excluded game, restoring its version when updates are disabled, and removing
or reclassifying ownership scope. `ManifestSettings` exercises opt-in defaults,
legacy migration, ordered sources, disabled/custom installations, and immutable
snapshots. A mutation reversing the Python identity comparison failed its
wrong-ID test; restoring the comparison passed.
`ManifestRecovery` covers early companion HTML publication and result-before-ack
ordering. The native acquisition suite also covers a saturated telemetry queue
without losing the recovery outcome, Ready-state disable/re-enable, branch
completion during an active job, and cancellable OS quota-lock contention.

The Auto LC Setup UI review found and fixed untagged async completions, refresh
overwriting drafts, and retry failure leaving its button disabled. The reviewer's
second pass passed nine isolated UI-handler checks. Desktop/mobile layout was
checked using rendered bounds and computed styles. Screenshots were captured,
but image input was unavailable; no pixel-level visual claim is made.

## Local test cleanup

After live tests, the original installed `LumaCore.dll`, `LumaCorePayload.dll`,
and `lumacore.toml` were restored from the temporary backup. Loopback fixture
servers and Frida sessions were closed. Test-only retry assets and acknowledgment
files were removed from the installed Steam tree. Katana ZERO and its unpinned
test Lua remain installed. Final build outputs are under `build/Debug` and
`build/Release`; this work was not committed or published.

## Open rollout checks

DepotBox `/api/direct-lua` returns Lua and build-details returns pins. Public
`/api/docs` returned 404; `/docs` and site root returned 403 during this pass.
No raw-manifest endpoint was inferred from those failures.

Live Hubcap/Ryuu generation, beta/language variants, newly introduced depots,
family-sharing changes, PICS transient empty primary vectors, restore under real
library churn, and pending-result-22 recovery still need their specific evidence.
Workshop runtime coverage is not claimed.

The empty-primary guard is limited to the hash-verified config-refresh caller at
RVA `0x517ebf`; other callers keep Steam's result. Static review established that
content-update callers convert false into error 23 and pause. The guard remains
off by default until a real transient PICS refresh proves the selected path.

Optional backup refuses additions after 256 MiB or 4096 scanned entries, and
restore is bounded to 2048 manifests and 256 MiB per pass. It never prunes
installed/target manifests. Local contract checks cover backup and restore.
