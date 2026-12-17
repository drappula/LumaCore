# Manifest auto-updater

## Steps

- [ ] Verify the acquisition hook and Steam's retry lifecycle on the supported build.
- [x] Implement bounded, local-first manifest acquisition and atomic publication.
- [x] Connect Hubcap and SteaMidra's source, credential, and update settings.
- [ ] Add Ryuu bundle support and establish DepotBox's manifest-download capability.
- [ ] Integrate pin policy, ownership checks, and the empty-depot refresh guard.
- [ ] Validate installs, updates, retries, and optional backup/restore before rollout.

## Recommendation

Use BetterSteamTools' **per-manifest acquisition hook** as the primary trigger,
with Aether's **background acquisition and credential-sharing approach** behind
it. The hook waits briefly for a shared acquisition job before calling Steam's
original function. Workers fetch the exact requested manifest and publish it into
`<Steam>/depotcache`; Steam selects the update and downloads the game content.

SteaMidra configures sources, credentials, and which games follow updates.
LumaCore performs runtime acquisition even when SteaMidra is closed. Keep Ryuu,
Hubcap, and DepotBox in the design, but distinguish their actual capabilities:
the inspected DepotBox endpoint returns Lua, not manifest bytes.

This is a proposed implementation, informed by source review and static RE on
2026-10-29. A live Steam update with the proposed hook has **not** been tested.

## 1. What the evidence establishes

### Current failure path

The reported symptom is an unpinned game selecting a newer manifest and showing
**"No internet connection"** in Downloads. Pinning the installed manifest can
hide that update; fetching manifests and choosing whether to pin are separate
responsibilities.

LumaCore's [ManifestFetch](../source/runtime/ManifestFetch.cpp) currently starts
two independent jobs from `ContentServerDirectory.GetManifestRequestCode#1`:
one resolves a request code, the other downloads a manifest from LuaTools.
`Resolve()` waits only for the code. The archive job can finish after Steam has
already entered its network acquisition path. Its per-session attempted set also
prevents another archive attempt after a transient failure.

The outgoing service call is **EMsg 151**; **147 is the response**. Aether's source
reports builds where this service bypasses its wire hook. LumaCore needs runtime
coverage checks rather than assuming this trigger always fires.

Earlier probes returned 403 from OpenSteamTool and 502 from the other two code
mirrors. One LuaTools GET for a locally installed depot/GID returned 200 with
101,632 bytes and the manifest header magic. These observations establish a
working archive sample and failed code lookups, **not** universal archive coverage
or proof that every request-code provider is permanently retired. BST still has
a depot-aware `/<app>/<depot>/<gid>` request-code route.

### Steam binary

Target: `C:\Program Files (x86)\Steam\steamclient64.dll`, 26,547,864 bytes.
SHA-256: `253e0a11a4415b38c78a42f7bdd6ecc426455f06c1ba6453a48090df3142dbbc`.
Addresses below are static image VAs; they are evidence, not portable hook offsets.

| Location | Observed behavior |
|---|---|
| `0x1384d9a20` | Per-manifest acquire function corresponding to BST's `YldLoadDepotManifest` role. |
| `0x1384d9aca`–`0x1384d9adb` | An existing in-memory entry returns its stored result **without a disk check**. |
| `0x1384defb0` | Path helper referencing `%s/depotcache/%d_%llu.manifest` at `0x13928f418`. Its output is Steam string storage; its C++ class is not established. |
| `0x1384d9b11`–`0x1384d9b78` | On a new entry: construct the path, check the file, parse it, compare the loaded GID. |
| `0x1384d9b7a`–`0x1384d9b81` | Store result 1 and the loaded manifest pointer after a successful local load. |
| `0x1384d9be0`–`0x1384d9c1a` | Only if that pointer is absent, call `0x13869ab30`; store result 3 if initiation fails. |

Register flow agrees with BST's six-argument shape: two opaque pointers in RCX
and RDX, app ID in R8D, depot ID in R9D, GID at entry RSP+0x28, and a sixth
argument at RSP+0x30. BST calls the sixth argument `branch`; its complete semantics
remain to be confirmed. Results are read/written through EAX. Verify the detour's
return type and argument handling before installation; do not copy an old RVA.

**Consequence:** a valid root-depotcache file available before a fresh acquisition
avoids the manifest network path. Publishing it later does not necessarily repair
an already-cached failure. The retry/release lifecycle is therefore an acceptance
gate, not an assumed 30-second automatic recovery.

Retained Rizin evidence:

- `ev_e7fa862b886ad3253b95be1a7ec9aa40cc36dc589894a9d4023bd83cebbf76ce`
- `ev_c6e8c4bba81644b16d3829c68950f89de44c97adaae5828b473ed0f6af874114`
- Export: `C:\Users\mallusrgreat\AppData\Local\Temp\opencode\lumacore-manifest-bst-evidence-20261029.json`

These are static disassemblies, not execution traces. Helpers' semantic names are
inferred from data flow and strings. The export preserves raw output and tool
limitations; the binary's digest was unchanged by the focused commands.

### What changes after reviewing BetterSteamTools

| Topic | Finding | Design consequence |
|---|---|---|
| Trigger | BST pre-seeds in `YldLoadDepotManifest`, immediately before the original acquire function. | Use this as the demand trigger; dependency construction alone cannot synchronize publication with the disk read. |
| Timing | BST passes 5,000 ms as a **receive timeout**; its HTTP implementation has separate phase timeouts and repeated reads. | Enforce a caller deadline independently of HTTP. A 5-second receive timeout is not a 5-second wall-clock limit. |
| Concurrency | BST returns false when another fetch owns the same key. | Join the existing job and wait within the remaining caller budget instead of immediately taking Steam's failing path. |
| Local files | BST only checks existence on an existing cache hit; downloaded bodies get head/tail checks. | Validate existing files as well as downloads, including depot/GID identity and section bounds. |
| Cache location | Both the binary and BST's recorded observations identify root `depotcache`. | A file found only in `config/depotcache` must be published to the root cache. Cloud synchronization of that directory is not established. |
| Large manifests | BST documents files around 19 MB and uses a 64 MiB limit. | Give manifest transfers a larger bounded profile than LumaCore's current 8 MiB. |
| Empty depot lists | BST rejects a transient empty primary list during appinfo refresh. | Add the corresponding guarded behavior in LumaCore's existing dependency hook after validating the caller's failure path. |

Aether's `EnsureSelectedManifests` visits both primary and shared vectors without
requiring an explicit pin. It therefore **does support unpinned entries** reaching
that hook. Its async fetch can win the race, but does not guarantee it. BST also
describes Workshop coverage at the lower hook; verify that separately before
advertising Workshop support.

## 2. Acquisition module and hook

The hook should know only the requested IDs and the maximum time it may wait.
Provider selection, local lookup, retries, credentials, and publication belong
behind one small `ManifestFetch` interface:

```text
EnsureAvailable(request, caller_deadline) -> Ready | Pending | Unavailable(reason)
Request = copied app ID, depot ID, exact uint64 GID, verified branch context

YldLoadDepotManifest hook:
  deadline = monotonic_now + preseed_wait_ms
  if the request is eligible:
      EnsureAvailable(request, deadline)
  call the original with every argument unchanged
  return the original result
```

Use LumaCore's `LM_HOOK`/`LM_INSTALL` pattern and its hash-specific pattern table.
Record missing patterns through `HookStatus`. Register the hook for the actual
Steam module selected by LumaCore's existing installation path.

LuaTools' `steam-monitor` feed already publishes `YldLoadDepotManifest` for the
recorded Steam DLL hash, with RVA `0x4D9A20`, matching the static analysis above.
LumaCore's default pattern source now uses that feed and a source-specific cache
under `lumacore/pattern/luatools`. This removes the missing-entry blocker for this
build; the detour and live retry validation are still implementation steps.

### Worker and waiting contract

- Run HTTP, cache scanning, validation, and file publication on owned workers.
  The hook only submits/joins work and waits on a shared completion signal.
- One in-flight acquisition per `(depotId, gid)`; keep app/branch context for
  provider routing. Concurrent consumers share the result. App-scoped bundle
  downloads additionally coalesce by provider, app, branch, and config revision.
- Start the caller deadline at hook entry. Queueing and waiting consume the same
  budget; each fallback does not receive another five seconds. No filesystem
  scan, blocking future destructor, or unbounded lock wait may extend that budget.
- Begin with a bounded two-worker pool and one concurrent Hubcap generation per
  process. Prioritize real demand over optional prefetch. Keep queue/state sizes
  bounded and report saturation.
- A caller timing out leaves the job alive. Give the job its own deadline and
  request-owned cancellation, including slow/trickling responses. Give individual
  providers shorter attempt budgets so fallback has time within that deadline.
  Workers must not call back into Steam or acquire locks held by the waiting caller.
- Use immutable configuration snapshots and owned strings. Retain no borrowed
  Steam pointers in workers. Stop and join workers outside `DllMain` before unload.

First-attempt success is conditional: the exact manifest must be published within
the wait budget, and Steam must perform a fresh local lookup. Slow providers,
missing manifests, and existing failure entries can still produce a Steam error.
Measure additional hook waiting separately from time spent in Steam's original.

### Eligibility and pin policy

`LuaLoader::HasDepot(depotId)` is the starting membership check. It compares that
ID against ownership sets of **app IDs**, so it is not sufficient to classify a
depot belonging to an owned app. Also check the request app and verified
depot-to-app relationships against `IsSteamProvidedApp`, including shared depots.
Unresolved relationships must not justify overwriting a successful Steam reply.

Acquisition serves whichever GID Steam actually requests. Explicitly pinned games
continue requesting their selected version; auto-update games must have their
effective pins removed. SteaMidra already generates `00_LetUpdate_override.lua`
and calls `skipmanifestpin`. That flag skips fallback/installed pinning but does
not by itself erase an existing explicit entry in `ManifestOverrides`. Test the
full reload/order behavior when enabling or disabling updates.

Keep Steam's appinfo, branch, language, platform, and shared-depot selection as the
source of requested IDs. Never substitute a provider's stale/latest GID for the
requested one or stamp ACF build/installed state after merely fetching a manifest.
A newly added depot or changed decryption key can still require a SteaMidra
metadata/key refresh; a manifest downloader alone does not supply that capability.

## 3. Sources and credentials

Keep the user's selected source order. A suggested order is local files, then
LuaTools, Hubcap, and Ryuu; users may select only their preferred source. A failing
source must not prevent another configured source from being tried.

| Source | Contract found in the inspected code | Adapter |
|---|---|---|
| LuaTools | `GET https://manifest.luastools.xyz/m/{depotid}/{gid}`; raw manifest; no key. | Exact-manifest download; the first Free Sources leg. |
| Hubcap | `GET https://hubcapmanifest.com/api/v1/generate/manifest?depot_id=...&manifest_id=...`; `Authorization: Bearer ...`; raw manifest in SFF and Aether. | Exact-manifest generation, usage/quota handling. |
| Ryuu | Premium `GET https://generator.ryuu.lol/api/download/{appid}` with `X-Auth-Key`; default ZIP. SFF also supports a separate reseller route. | Fetch a bundle, extract only the exact requested manifest, validate it, and cache it. Honor configured credential type and branch. |
| DepotBox | SFF's `GET https://depotbox.org/api/direct-lua?appid=...` with `X-API-Key` returns **Lua text**; its build-details route returns depot/GID metadata. SFF obtains missing manifest bytes from other mirrors. | Keep metadata/setup support; establish a documented raw/bundle manifest endpoint before offering DepotBox as a standalone runtime manifest source. |
| wudrm | `GET https://gmrc.wudrm.com/manifest/{gid}` returns a 64-bit manifest request code as plain text (Cloudflare edge; ASSella falls back to Chrome TLS impersonation). No key. | Free Sources leg, last in the chain: request code, then redeem on the CDN (below). |
| ManifestDeX | `GET https://manifest.manifestdex.com/{gid}` returns a request code (`manifest_request_code`/`code`, text or JSON). No key. | Free Sources leg, second in the chain. |
| steam.run | `GET https://manifest.steam.run/api/manifest/{gid}` returns JSON with `content` = request code. No key. | Free Sources leg, third in the chain. |

### Free Sources

`wudrm`, `manifestdex` and `steam.run` are the credential-free request-code
mirrors; LuaTools is the credential-free raw archive. They are not separate
choices in SteaMidra. `sources = ["free"]` is one source that walks them in a
fixed order and stops at the first manifest that passes
`ManifestIdentity::Matches`:

```text
luatools  ->  manifestdex  ->  steamrun  ->  wudrm
```

The archive is first because it is a single request and needs no CDN round
trip; the mirrors follow in the order that has answered most reliably. The
winner is reported as `free/<route>` in `status.json` and the log, so a dead
route is visible without guessing. A route that answers with a stale or
mismatched manifest is a miss: the chain keeps walking instead of publishing
it.

A mirror gates on its User-Agent: ManifestDeX answers only `ManifestDeX/1.0`
and returns the Cloudflare interstitial for anything else (checked 2026-12-07 —
the same request with a browser or Valve agent is a 403). steam.run and wudrm
want Valve's client string and `curl/7.88.1`. The per-route agents are
`free_manifestdex_user_agent`, `free_steamrun_user_agent` and
`free_wudrm_user_agent`, so a mirror can be re-gated without a rebuild.

A request-code route is two requests. The code is minted for `(depot, gid)` and
redeemed at
`GET https://<host>/depot/<depot>/manifest/<gid>/5/<code>` on a server named by
`IContentServerDirectoryService/GetServersForSteamPipe` (cached an hour, four
servers tried, built-in `client-download.steamcontent.com` fallback). The
response is a small ZIP whose single non-directory member is the uncompressed
Valve manifest; `UnpackCdn` bounds member count, sizes and encryption flags,
then verifies depot/GID before publication. No depot key is required — Valve
leaves the manifest sections plaintext and only filename maps may be encrypted,
which Steam decrypts itself from the key it already holds. A gid-only mirror
cannot name the depot, so a mirror that answers with a code minted against
another depot fails at the CDN; that shows up as a miss on that route, not as a
wrong manifest, because publication is identity-checked.

The mirrors are usually faster than a full archive download but they can be
rate-limited or Cloudflare-challenged. They carry no quota accounting and no
negative cache of their own; the shared job retry schedule covers them, and the
LuaTools leg keeps working when all three are down.

For Ryuu, add a pinned, minimal ZIP reader (for example miniz) in its adapter.
Bound compressed size, total expanded size, per-entry size, and entry count;
verify ZIP CRC and manifest identity. Reject path traversal and ambiguous duplicate
members. A bundle that lacks the requested GID is a miss even if it contains a
newer or older one. Runtime acquisition does not execute downloaded Lua or apply
its pins. SFF prefetch remains useful but cannot replace runtime support while
SFF is closed. A localhost SFF broker would impose that availability dependency.

### SteaMidra-to-LumaCore contract

Use Aether's DPAPI CurrentUser approach, with a LumaCore-owned versioned format:

```text
<Steam>/lumacore/provider_credentials.dat
  DPAPI(CurrentUser, UI forbidden) over a small UTF-8 TOML document
  schema_version = 1
  hubcap_api_key, ryuu_premium_key, ryuu_reseller_key, depotbox_api_key
```

TOML reuses LumaCore's existing parser; Aether's JSON format is a reference, not a
cross-project compatibility requirement. SFF retains its current secret store
and exports only the needed keys. Bound file size, reject malformed versions and
header control characters, restrict file access, and wipe temporary plaintext
buffers where practical. Never log keys, auth headers, or credential-bearing URLs.

Export atomically after key save/clear/import, Steam-path changes, installation,
and startup reconciliation. Refresh the DLL's snapshot on file changes; publish
credentials before enabling the matching provider. A missing or undecryptable
blob makes authenticated sources unavailable with a specific status.

The writer belongs at SFF's settings integration, not inside encryption helpers.
`sff/core/storage/settings.py:set_setting` currently logs raw values; redact hidden
settings as part of this integration before passing additional provider secrets.

### Quota and retry policy

Treat Hubcap's `/generate/usage` response and rate-limit responses as authoritative.
The reference code's 1,500/day figure is a planning default, not a universal
account entitlement or a verified reset timezone. Distinguish single-manifest
generation from bundle generation and ordinary downloads.

Share versioned usage/reservation state between SFF and LumaCore under
`<Steam>/lumacore/state/provider_usage.toml`, keyed by provider/account identity
without storing the key. Use the same OS-backed lock protocol in both languages,
released on process death. Do not steal a live lock merely because it is old.
Reserve per actual network attempt; a timeout may still consume server quota, so
only refund when the request definitely was not sent or the provider confirms no
charge. Otherwise reconcile with usage.

Cache definitive misses **per provider and request**, initially for ten minutes.
An archive 404 must not suppress Hubcap or Ryuu. Timeouts/5xx use bounded backoff;
401/403 disable that credential until a change or deliberate recheck; 429 honors
`Retry-After`/reported reset. Continue to eligible alternatives on all these
failures, not just on 404. Missing credentials are distinct from missing content.

Schedule retries on the worker's timer, rather than requiring the hook to fire
again. Proposed delays are 30, 60, 120, 300, 600, and 900 seconds after the initial
attempt, with a finite retry budget. A per-request explicit retry or credential
change can invalidate the relevant cache entry. Avoid BST's global "any app is
downloading" heuristic for bypassing every game's negative cache. Cache hits and
credential skips do not consume network-attempt budgets or generation quota.

## 4. Cache, validation, and transport

The publication target is always the current Steam installation's root
`depotcache/<depot>_<gid>.manifest`. Resolve it from the active installation;
validate any registry fallback. A configured alternate cache is a source to copy
from, not proof that Steam will read that location.

Search root depotcache, `config/depotcache`, and configured local backups. A file
found outside root depotcache is only `Ready` after successful publication there.
Positive validation can be memoized by file identity/size/mtime with rechecks;
negative local lookups need a short TTL and invalidation after a new publication.

Validation must check:

- Payload magic `0x71F617D0`, bounded section lengths, metadata magic `0x1F4812BE`,
  required sections and terminal marker `0x32C415AB` at the correct boundary.
- Metadata depot ID and full uint64 GID against the request; reject overflows,
  truncated/overlong varints, and malformed fields. Reuse generated protobuf
  support where suitable rather than copying a permissive parser verbatim.
- Complete transfer/container decoding and per-manifest limits. Header/tail magic
  alone does not prove that the interior is complete, and identity is not a
  cryptographic authenticity check; Steam retains its normal validation.

Write a process-unique, exclusively created staging file beside the destination;
validate, flush/close, then atomically replace using wide-character Windows paths.
Recheck a concurrent writer's valid destination before replacing it. Validate
pre-existing files too, recover corrupt entries, and remove abandoned staging
files without deleting a valid installed/target manifest.

Extend `RuntimeHttp` with a typed request-options interface for headers, a real
job deadline/cancellation, response headers, and byte limits. Preserve the current
Lua HTTP limits. Manifest bodies get a proposed 64 MiB cap; bundle adapters need
separate aggregate limits. SFF and LumaCore must enforce matching identity rules.

LumaCore's current 12-second `WinHttpSetTimeouts` values, like BST's, are per-phase
timeouts, not a total deadline. Test trickling responses and allocation limits.
Credential headers must not follow redirects to unrelated origins or HTTPS-to-HTTP
downgrades; handle redirects explicitly for authenticated provider requests.

## 5. Existing hooks and update-state correctness

### Dependency construction

LumaCore **already hooks `BuildDepotDependency`** in
[ManifestBind.cpp](../source/hooks/client/ManifestBind.cpp), including installation
at `ManifestBind::Install`. Extend that hook instead of installing a competing
detour. It currently applies overrides to the primary vector.

BST's empty-list guard addresses a second failure: during appinfo/PICS refresh,
a transient empty primary vector can be committed as a completed update with no
download. Reproduce and validate the current caller's clean `false` path before
adding a guard after the original returns success. Apply it to managed apps known
to require primary depots, using prior successful/declared depot information.
Shared redistributables must not mask a missing primary list; genuinely depotless,
shared-only, or legitimately changed apps must not be blocked indefinitely.

Use this hook for verified depot/app context and pin handling. Optional targeted
prefetch may reduce latency, but do not generate manifests for every library game
during startup dependency construction. Review primary/shared pin handling
together and preserve users' explicit version choices.

### Request-code bridge and retry recovery

The 151 send handler may enqueue the same acquisition with no wait. It is a
secondary trigger only, and might be unavailable on a particular Steam build.
The file-acquisition path must not fabricate a 147 success or placeholder code.

Preserve successful genuine replies. Keep explicitly configured Lua/custom
request-code compatibility separate during rollout; changing a local file into a
synthetic code is not valid compatibility. Remove unused default-mirror dependence
only with a documented migration, updating both dispatch tables and declarations.

Test publication after a pending or failed Steam entry exists. Determine whether
ordinary retry, cancel/resume, or another supported lifecycle event creates a
fresh acquire. If automatic reacquisition does not happen, implement and verify a
targeted retry integration before calling the feature fully automatic. Directly
mutating unknown Steam cache entries is not part of this plan.

### Optional resilience

Archive validated manifests to `<Steam>/lumacore/backup/<appid>/` after acquisition.
An asynchronous startup restore and indexed local lookup reduce repeat downloads;
they cannot discover a missing future GID by themselves. If adding an ACF-removal
trigger, cover every Steam library, not just the root `steamapps` folder. Keep
installed and selected target manifests when pruning the bounded backup cache.

## 6. Configuration and migration

Proposed non-secret settings; `sources` is controlled by SteaMidra's source picker:

```toml
[manifest_update]
enabled = true
sources = ["free", "hubcap", "ryuu"]
preseed_wait_ms = 5000
request_deadline_sec = 60
max_manifest_bytes = 67108864
negative_ttl_sec = 600
credentials_file = "lumacore/provider_credentials.dat"
restore_on_start = false
```

This enables acquisition, not automatic unpinning. SteaMidra's existing per-game
update choice controls effective pins. DepotBox becomes eligible in this manifest
source list once its byte-serving contract is established; its metadata/setup
choice stays available in SFF. Show capability and credential errors explicitly.

Honor existing `archive_enabled`, `archive_url`, and `archive_dir` as migration
inputs when the new section is absent, retaining `{appid}/{depotid}/{gid}` tokens.
New settings take precedence. Keep `urls`/Lua request-code settings in their
separate compatibility role with a deprecation notice; do not silently parse and
ignore user configuration. Test disabled and custom-source installations.

Publish configuration atomically and consume immutable snapshots. Use existing
status/log reporting for missing hook, queued, fetching, ready, unavailable,
credential error, quota reset, and retry time. Retain "Update all manifests" as an
explicit repair/preparation action. A provider miss must not silently re-pin a
game or claim it is playable/up to date; Steam may still gate launch for updates.

## 7. File-level implementation map

| Repository / files | Work |
|---|---|
| LumaCore `source/hooks/client/DepotManifestLoad.h/.cpp` (new), hook registration | Demand hook using verified ABI and the shared acquisition interface. |
| LumaCore `source/runtime/ManifestFetch.h/.cpp` | Owned worker lifecycle, single-flight results, provider routing, deadlines, retry scheduler, local lookup. |
| LumaCore `source/runtime/ManifestIdentity.h/.cpp`, `DepotCachePublisher.h/.cpp` (new) | Manifest validation and atomic publication, used by every source and restore. |
| LumaCore `source/runtime/ManifestProviders.h/.cpp`, `ProviderCredentials.h/.cpp`, `ProviderQuota.h/.cpp` (new) | Concrete raw/bundle adapters, DPAPI TOML reader, shared usage protocol. Keep ZIP details private to the bundle adapter. Free Sources lives here too: the four-route race, request-code parsing, CDN directory cache and `UnpackCdn`. |
| LumaCore `source/runtime/RuntimeHttp.h/.cpp` | Header/deadline/stream-limit options and cancellation without widening Lua HTTP capabilities. |
| LumaCore `source/hooks/client/ManifestBind.cpp`, `source/config/LuaQuery.cpp`, `LuaBindings.cpp` | Depot/app context, scoped empty-list guard, effective pin policy and reload behavior. |
| LumaCore `source/hooks/client/NetPacket_Manifest.h/.cpp`, `NetPacket.cpp` | Secondary enqueue trigger, preserve genuine replies, explicitly migrate code-fetch compatibility and dispatch. |
| LumaCore `source/config/Settings.h/.cpp`, `lumacore.toml.example`, `source/runtime/HookStatus.h/.cpp` | Configuration migration, snapshots, and observable acquisition status. |
| LumaCore `source/core/entry.cpp`, `source/core/Orchestrator.cpp`, `source/CMakeLists.txt` | Hook/worker start and stop, new files, required libraries and pinned ZIP dependency. |
| Pattern distribution | Consume LuaTools' hash-specific `YldLoadDepotManifest` entry; verify resolution on the actual loaded module and record unsupported builds. |
| SFF `sff/network/provider_credentials.py` (new), `sff/core/storage/settings.py`, `sff/app_injector/lumacore.py` | DPAPI export after settings/install events, secret redaction, configuration synchronization. |
| SFF `sff/manifest/downloader.py`, `sff/lua/endpoints.py`, `sff/network/store_browser.py` | Match provider contracts, share quota accounting at actual generation call sites, validate/cache manifest bytes. |
| SFF `sff/game/update_prompt_override.py`, `sff/gui/web_bridge.py`, relevant GUI bridges and CLI settings | Source/capability selection, key management, per-game auto-update choice, status and retry controls. |
| Optional LumaCore `source/runtime/ManifestRestore.h/.cpp`, `DirWatch.cpp` | Indexed local backups and multi-library restore triggers. |
| Documentation | Update this plan, `docs/LumaCore.md`, examples, and each repository's required release notes as behavior ships. |

## 8. Verification and rollout

Start with a local-file/stub-backed hook proof on the recorded Steam build, then
ship an opt-in LuaTools/Hubcap slice with SFF configuration. Add Ryuu and resolve
DepotBox's capability before representing all requested sources as supported.
Backup/restore can follow. Mark the steps above as implementation completes.

Required behavioral checks:

1. **Fresh acquire:** a valid exact manifest published before the original call
   is consumed from root depotcache; trace the absence of a manifest-code/CDN
   request for that acquisition. Verify the game content update completes.
2. **Late publication:** delay a stub beyond the hook budget, let Steam cache
   pending/failure, publish, and exercise the verified retry lifecycle. Completion
   must not depend on an assumed periodic cache reset.
3. **Deadline and concurrency:** concurrent callers for one key share one job and
   publication; a slow first caller does not make another return immediately.
   Slow DNS, trickled bodies, disk stalls, queue saturation, and provider fallback
   cannot extend the additional caller wait beyond its deadline, apart from
   ordinary scheduling tolerance. Cancel/unload leaves no worker using DLL code.
4. **Content and filesystem:** correct raw/ZIP manifest, wrong depot/GID, empty or
   corrupt existing file, HTML, malformed section/varint, truncation, oversized
   response, duplicate/traversing ZIP entries, Unicode path, and concurrent writer.
   Include a manifest larger than 8 MiB. A config-only cache hit is published.
5. **Sources and quota:** archive 404/5xx/timeout still reaches an eligible next
   source; no-key/401/429 remain distinct; a stale Ryuu bundle cannot satisfy a
   newer request. Exercise two-process reservations, uncertain timeout charges,
   key rotation, and reset handling without spending production quota in tests.
6. **Update policy:** install, update, verify, pinned version, auto-update toggle
   and reload, owned/family-shared app with a different depot ID, DLC/shared depot,
   beta/language selection, newly introduced depot, and unknown parent context.
   Steam alone commits downloaded build/installed state.
7. **PICS refresh:** nonempty primary -> transient empty primary -> restored
   primary, including an unrelated shared redistributable. No empty-config false
   completion; legitimate depotless/shared-only apps retain normal behavior.
8. **Compatibility:** unavailable pattern, bypassed service hook, disabled
   acquisition, custom legacy URLs, SFF closed, restart, and offline local hit.
   Missing primary-hook coverage is reported as degraded, not guaranteed recovery.

Run meaningful module/contract tests for these cases and the affected builds.
Live proof is still required for hook ABI, caller lock context, chunk-download
success, and retry transitions. Static analysis cannot substitute for those tests.

## References

- LumaCore: [ManifestBind.cpp](../source/hooks/client/ManifestBind.cpp),
  [ManifestFetch.cpp](../source/runtime/ManifestFetch.cpp),
  [NetPacket_Manifest.cpp](../source/hooks/client/NetPacket_Manifest.cpp),
  [RuntimeHttp.cpp](../source/runtime/RuntimeHttp.cpp),
  [LuaQuery.cpp](../source/config/LuaQuery.cpp).
- BetterSteamTools checkout `4747385bdc7c92fb422e63419a5093566b3bf626`:
  `src/Hook/Hooks_Manifest.cpp:136-237`,
  `src/Utils/SteamMetadata/ManifestCache.cpp:131-204`,
  `src/OSTPlatform/Windows/Http.cpp:74-201`,
  `src/Hook/Hooks_NetPacket.cpp` (depot/app ownership and placeholder-code notes).
- Aether checkout `b71c9ad591e542f5dff1cf521c2ac94cccc92df9`:
  `AetherDLL/AetherCore/hooks/steamclient/DepotHooks.cpp:120-160`,
  `network/ManifestFetch.cpp`, `network/ManifestIdentity.cpp`,
  `security/ProviderCredentials.cpp` under `AetherDLL/AetherCore`.
- SFF: `sff/lua/endpoints.py:392-440,742-818,858-893`,
  `sff/manifest/downloader.py:339-379`,
  `sff/game/update_prompt_override.py`, `sff/core/storage/settings.py:88-118`.
