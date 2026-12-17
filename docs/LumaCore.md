# LumaCore — Feature Reference

This document describes every subsystem in LumaCore, its purpose, the Steam internals it touches, and the configuration interface exposed to SteaMidra via Lua scripts.

---

## Injection chain

Steam loads DLLs from its own directory on startup.  LumaCore exploits this by placing a thin proxy DLL alongside `steam.exe`:

- `xinput1_4.dll` — forwards XInput 1.4 exports and loads `LumaCore.dll` from a worker thread after DllMain

When Steam starts, Windows loads the proxy DLL before any game code runs.  The proxy's `DllMain` loads `LumaCore.dll` and returns.

`LumaCore.dll` then:

1. Copies `steamclient64.dll` to `bin\lcoverlay.dll` (with retry logic in case the file is locked).
2. Loads `lcoverlay.dll` explicitly so it has an independent module handle.
3. Reads the current Steam build ID from `steam.exe!GetBootstrapperVersion` and stores it for diagnostics + status surfacing.
4. Synchronously primes the runtime pattern cache from disk for both `steamclient64.dll` and `steamui.dll`, so the first hook installer sees a populated pattern map without waiting on the network.
5. Spawns a worker thread that installs all hooks, kicks off the network refresh path for the per-build pattern files in the background, and starts the Lua directory watcher.

The copy step is necessary because hooking the live `steamclient64.dll` while it is already mapped into the process would require patching code that is in use.  Hooking the private copy avoids race conditions and keeps the original file untouched on disk.

---

## Pattern resolution (`source/patterns/PatternFetcher.cpp` + `ByteScan.cpp`)

LumaCore locates Steam internal functions through a runtime pattern map. At startup the fetcher hashes `steamclient64.dll` and `steamui.dll` (lowercase hex SHA-256), looks up a matching `<sha>.toml` for each, and stores the parsed entries in an in-memory map keyed by function name. Each entry has a `name`, an `rva` relative to that DLL's image base, and a byte `sig` with `?` or `??` wildcards.

### Pattern file format

Section keys are FNV-1a 32-bit of the function name (offset basis `0x811c9dc5`, prime `0x01000193`), filenames are the lowercase-hex SHA-256 of the inspected DLL, fields are `name`, `rva`, `sig`:

```toml
[0x82428E37]
name = "BBuildAndAsyncSendFrame"
rva  = "0xD15DD0"
sig  = "48 8B C4 55 48 8D 68 A1 48 81 EC C0 00 00 00 48 89 70 18"
```

LuaTools' steam-monitor feed uses this schema. Matching native TOMLs can be placed in `<Steam>\lumacore\pattern\luatools\` without conversion.

### Source priority

For each DLL, the fetcher first reads `<Steam>\lumacore\pattern\luatools\<sha>.toml`. A usable cache avoids network requests. On a cache miss it tries:

1. **User mirror** (optional): `[pattern_fetch] mirror`, substituting `{subdir}` (`steamclient` or `steamui`) and `{sha}`.
2. **LuaTools**: `https://git.lua.tools/luatools/steam-monitor/raw/branch/pattern/<subdir>/<sha>.toml`.
3. **GitHub mirror**: `https://raw.githubusercontent.com/madoiscool/steam-monitor/pattern/<subdir>/<sha>.toml`.
4. **jsDelivr mirror**: `https://cdn.jsdelivr.net/gh/madoiscool/steam-monitor@pattern/<subdir>/<sha>.toml`.

Each failed native fetch, parse, or signature check advances to the next source. A 404 does not short-circuit independent mirrors, which may publish at different times. Source URLs and cache namespace are shared in `source/patterns/PatternSources.h`.

LuaTools also writes single-character sig wildcards (`24 ? 56`); the parser normalizes them to `??` before validation, so both feeds share one scanner.

LuaTools publishes only the entries its own mod needs, which is fewer than LumaCore's hook set. After the authoritative table is accepted, the fetcher also reads the `michelegoku3/MigoReleases` tables for the same DLL hash and adds any names the first table lacks. The LuaTools entry wins on a name collision, and the merged union is written to the cache so later launches resolve every name without refetching.

Both IPC loaders use the same built-in mirrors with **branch `ipc`, component `steamclient`**, not `pattern/steamclientipc`. Their compatible interface/method tables are cached in `<Steam>\lumacore\pattern\luatools\steamclientipc\<sha>.toml`.

The source-specific directory prevents an older feed's cached table from suppressing the first LuaTools download. Older files under `lumacore\pattern` are not removed. `pattern_fetch.gitflic_enabled` is obsolete and logs a migration notice when present. The native `.sig` policy remains controlled by `require_signed`; LuaTools currently serves the tested native tables without sidecar signatures, so strict mode requires a compatible signed source.

### Cache and atomic writes

Cache writes go through `<sha>.toml.tmp` followed by `MoveFileExA(MOVEFILE_REPLACE_EXISTING)`, so a writer crash, power loss, or concurrent reads from multiple Steam-instance processes never expose a partially written file. Surviving `.tmp` files from a crashed writer get swept on the next successful fetch into the same directory.

### Fallback and graceful degradation

The hook installer macros call `ByteSearch(module, "FunctionName")`. It uses an in-range TOML RVA directly, or scans for the byte signature when the RVA is unavailable. The separate `PatternFetcher::Resolve` interface verifies signature bytes at the supplied RVA. Missing entries or unresolved addresses cause the installer to record a miss in `status.json` and skip that hook. A missing table for one DLL does not prevent loading the other DLL's table.

There are no compiled-in `*Sigs[]` arrays anymore. The runtime pattern map is the single source of truth; the legacy `hooks/PatternDb.h` header is gone.

### Pattern refresh

Steam updates select a new hash-specific cache file automatically. The manifest hook requests one network refresh when its required name is missing from a cached table. A failed refresh retains existing entries. Report missing builds with the DLL hash and LumaCore logs.

The runtime fetcher's own logs (`<Steam>\lumacore\misc.log`) note every overlay, cache, and network step so failed pattern resolution can be triaged from user logs.

---

## Hook modules

### DepotKeys (`hooks/client/DepotKeys.cpp`)

Hooks `LoadDepotDecryptionKey`.

When Steam mounts a depot it calls this function to fetch the AES-128 decryption key for that depot from the user's license data.  The hook intercepts the call, checks whether `LuaLoader` has a key for the requested depot ID (loaded from the `.lua` script provided by SteaMidra), and writes it into the output buffer.  If no key is known, the call falls through to the original function.

Lua interface:

```lua
addappid(1234567, 1, "0A1B2C3D...")  -- depot 1234567, decryption key
```

---

### IPCBus (`hooks/client/IPCBus.cpp`)

Hooks `IPCProcessMessage` and resolves `GetPipeClient` — both via pure byte-pattern matching.

Steam uses an internal IPC bus to route messages between its client service and the UI process.  The hook intercepts `IPCProcessMessage`, inspects the command code, and dispatches it to any registered LumaCore handlers.  Currently the following handlers are active:

- `GetSteamID` — returns a spoofed SteamID (see CmdUser below)
- `GetAppOwnershipTicketExtendedData` — returns a validated ownership ticket for apps in the Lua config

All other messages pass through unmodified.

Both `GetPipeClient` and `IPCProcessMessage` resolve through the same runtime pattern map every other hook uses; the address is verified against the TOML's sig at `module_base + rva` before any detour attaches. String cross-reference resolution was previously attempted for these two and reverted because the referenced strings can resolve to helper functions at early startup, producing a null pipe pointer and crashing Steam on the first IPC Handshake. Pattern-only resolution sidesteps that hazard.

---

### CmdUser (`hooks/CmdUser.cpp`)

Handles the `GetSteamID` and `GetAppOwnershipTicketExtendedData` IPC commands.

**GetSteamID**: returns the SteamID configured in `lumacore.toml` under `[user] steam_id`.  For Denuvo-protected titles, which embed the owning SteamID in the AppTicket and validate it at runtime, LumaCore uses `GetDynamicOwnerSteamID`.  That function searches `Steam\userdata\` directories for an account that has local app data for the requested game and returns that account's ID.  This avoids hardcoding a single SteamID for users who run multiple accounts.

**GetAppOwnershipTicketExtendedData**: serves a cached or forged AppTicket for apps listed in the active `.lua` config. LumaCore rejects stale tickets when the embedded app ID does not match the requested app. Steam Stub auto routes prefer an app-7 forged target ticket and log non-app-7 target tickets as fallback-only so they cannot look like the working path. `CmdUser` is the single owner for `IClientUser` ticket replies and writes Steam's fixed reply shape: reply tag, signed ticket total-size return value, fixed `pTicket(cbMaxTicket)` slot, `piAppId`, `piSteamId`, `piSignature`, and `pcbSignature`.

---

### ManifestBind (`hooks/ManifestBind.cpp`)

Handles the manifest-key binding that associates a depot manifest with the active decryption key.  When Steam mounts a manifest, it calls this function to verify that the manifest's encryption was produced with the key the user holds.  The hook ensures keys supplied via Lua are accepted for this check.

---

### DecryptionKeyHook (`hooks/client/DecryptionKeyHook.cpp`)

Hooks `ConfigStoreGetBinary` to intercept Steam's license decryption config reads.

When Steam needs a decryption key for an app license, it calls `ConfigStoreGetBinary` to fetch the encrypted blob. The hook checks the Lua config for a matching app and, if a key is available, writes it to the output buffer. Falls through to the original when no key is known.

Caches app tickets read from Steam's config store or the Windows registry under `HKEY_CURRENT_USER\Software\Valve\Steam\Apps\` for use by the AppTicket forge pipeline. Source tickets are validated against the active SteamID and their own standard app ID before they can be used for a target app.

Also hooks `CConfigStore::FlushToDisk` to protect the online-fix language synchronization. When ConfigStore flushes its in-memory state to disk it would normally overwrite the Spacewar (480) ACF's `UserConfig\language` field. The hook re-applies the target language after every flush so the ACF stays in sync until the next language change.

Resolves `CConfigStore::SetString` (without detouring it) so `SetConfigStoreStringEx` can write a `UserAppConfig\480` binary blob directly into ConfigStore's UserLocal store. This mirrors the exact format Steam uses when changing a game's language in Properties, keeping ConfigStore's in-memory cache consistent with the on-disk ACF.

---

### DenuvoAuth (`hooks/client/DenuvoAuth.cpp` + `runtime/ProtectionScan.cpp`)

Handles Denuvo-protected game authorization through Steam's internal pipe handshake.

When a Denuvo game launches, its DRM layer makes several IPC requests to Steam to verify the owner identity. DenuvoAuth tracks these via `PipeWatch` handshake events, scans the game's process modules for Denuvo packer signatures, and enters an authorization window for the first N handshakes. While the window is open, all IPC calls from that pipe see the spoofed owner SteamID instead of the borrower's.

Detection uses three methods in priority order:
1. **OEP pattern** — scans the entry-point section for the packed OEP byte signature
2. **Protected blob** — detects W+X sections with high entropy (7.0+), typical of Denuvo's code virtualization
3. **Legacy section string** — searches for the `DENUVO` string inside known Denuvo PE sections (`.arch`, `.srdata`, `.xpdata`, `.xdata`, `.xtls`)

If all three methods miss but an injected encrypted app ticket exists for the app, the auth path engages anyway as a safety net. The main game executable is always scanned regardless of size; DLLs below 80 MB are skipped as a perf optimization.

Lua interface:

```lua
forcedenuvo(1234567)  -- force Denuvo auth for this app even if scan misses
addprocess("game.exe", 1234567)  -- map process name to appId for match-by-exe
```

---

### PipeWatch (`hooks/client/PipeWatch.cpp`)

Monitors Steam's internal pipe handshake messages to build a live map of connected processes.

On every `Handshake` IPC command, PipeWatch inspects the connecting process: reads its environment block for `SteamAppId`/`SteamGameId`/`SteamOverlayGameId` variables, enumerates loaded modules to detect Steam/EOS/denuvo presence, and builds a `ProcessSnapshot` with the collected data. The snapshot feeds downstream systems like DenuvoAuth (pipe authorization window) and PacketRouter (appId resolution with retry).

---

### IpcDispatch + IpcHooks (`hooks/client/IpcDispatch.cpp`, `hooks/client/IpcHooks.cpp`)

Registers runtime ticket-spoofing IPC handlers through IPCBus's existing dispatch system.

Instead of installing its own `IPCProcessMessage` hook (which would collide with IPCBus), IpcDispatch converts a pre/post handler model into `IpcHandlerEntry` slots that IPCBus dispatches from its own hook. Handlers are registered at startup from per-interface registration functions and keyed on the same `funcHash` values resolved by `IpcLoader`.

The dispatch layer handles small utility post-processing such as `GetAppID`. Fixed-layout `IClientUser` replies (`GetSteamID`, `GetAppOwnershipTicketExtendedData`, `RequestEncryptedAppTicket`, `GetEncryptedAppTicket`) and `GetAPICallResult` callback rewrites are owned by `CmdUser` so duplicate pre/post adapters cannot shadow the validated response writers.

---

### EticketFetcher (`runtime/EticketFetcher.cpp`)

On-demand encrypted app ticket minting via HTTP GET.

When the Lua config calls `setEticket()` or `seteticketurl()`, the fetcher issues an HTTP request to the configured URL and writes the returned blob into LumaCore's credential store. The eticket then feeds into the AppTicket forge pipeline for Denuvo-protected games that need a valid encrypted ticket to pass the DRM check.

---

### OnlineFixInject (`hooks/client/OnlineFixInject.cpp`)

Detours `CreateProcessW` and `CreateProcessAsUserW` to inject `LumaCorePayload.dll` into game processes launched through the 480 route.

When Steam spawns a manual `-onlinefix` game process, the CreateProcess hook claims the queued executable, creates the process suspended, loads the payload DLL, and resumes the thread. LumaCorePayload then handles EOS bridge / lobby redirection for online-fix multiplayer. Steam Stub auto launches do not use this payload path.

---

### Runtime manifest acquisition

`hooks/client/DepotManifestLoad.cpp` hooks `YldLoadDepotManifest` on the supported
Steam build. It submits the exact app, depot, GID, and copied branch to
`ManifestFetch::EnsureAvailable` before invoking Steam with unchanged arguments.
The hook installs once and the runtime setting controls acquisition. Unsupported
ABIs and missing patterns appear in `status.json`.

Two owned workers share one job per depot/GID. They check root `depotcache`,
`config/depotcache`, app backups, and configured local sources, then try configured
providers in order. A local source is ready only after validation and publication
to the active Steam installation's root `depotcache`. Caller waiting and HTTP
transfers have independent monotonic deadlines. A caller timeout leaves the job
alive; failed providers have separate negative caches and bounded retries.

LuaTools supplies raw exact manifests. Hubcap supplies exact generation with a
Bearer key and shared quota reservations. Ryuu premium uses `X-Auth-Key` and an
app/branch ZIP; reseller uses `/secure_download` for public-branch ZIPs. Runtime
bundle extraction accepts only the requested depot/GID and checks CRC, sizes,
member names, duplicate members, and manifest section structure. DepotBox remains
available for setup metadata in SteaMidra; no standalone manifest-byte endpoint
has been verified.

**Free Sources** is the credential-free source and the only free option SteaMidra
offers. `sources = ["free"]` walks four routes in order and stops at the first
manifest whose depot/GID identity verifies: the LuaTools archive, then the
request-code mirrors ManifestDeX (`manifest.manifestdex.com`), steam.run
(`manifest.steam.run`) and wudrm (`gmrc.wudrm.com`). The mirrors hand out a
64-bit manifest request code only, so LumaCore redeems it on the Steam content
server named by `IContentServerDirectoryService`
(`/depot/<depot>/manifest/<gid>/5/<code>`) and unpacks the single-member ZIP. No
depot key is needed: filename maps may stay encrypted and Steam owns the key.
The group reports the route that answered as `free/<route>` in `status.json` and
the log, so a dead mirror is visible instead of guessed at.

SteaMidra's Auto LC Setup exports provider settings and DPAPI CurrentUser keys to
`lumacore/provider_credentials.dat`. The DLL refreshes snapshots after changes.
Shared `lumacore/state/provider_usage.toml` uses an exclusive byte-range lock on
`provider_usage.lock` in both languages. Pending and uncertain reservations remain
charged across usage probes; only definitely-unsent attempts are refunded.

Enable `[manifest_update] enabled = true` to opt in. See `lumacore.toml.example`
for timeouts, source order, local sources, and optional backup/restore. Existing
explicit `manifest_fetch.archive_*` settings migrate when the new section is
absent. `archive_dir` becomes a source, never a publication target. Request-code
`urls` and Lua callbacks retain a separate compatibility role with no default
mirrors. Genuine successful 147 replies remain untouched; a manifest file never
becomes a request code.

`BuildDepotDependency` records primary/shared parent context and applies effective
pins to both lists. `skipmanifestpin` removes active pins; sorted loading and
reload of the managed override restore explicit pins when auto-update is disabled.
Owned/family-shared parents stay outside acquisition. The bounded empty-primary
guard is experimental and off by default pending transient PICS-refresh proof.`ManifestRetry` records an exact manifest publication plus an observed result-3
acquisition failure. Its Steam UI companion resumes only that local failed download
through `SteamClient.Downloads.ResumeAppUpdate`, once per request. Paused, active,
newly completed, and unrelated downloads are excluded. The companion uses the existing
webhelper HTML delivery; `retry_debug_delivery` can opt into an already configured
DevTools port as fallback. `manifest_recovery` reports delivery and observed reacquisition.

Call `LumaCoreShutdown` outside `DllMain` to cancel and join acquisition workers.
The DLL remains pinned for its other hook lifetimes. Steam alone downloads chunks
and commits installed/build state. See `docs/ManifestImplementation.md` for test
coverage and rollout limits.

---

### SteamCapture (`hooks/capture/RuntimeCapture.cpp`)

Uses VEH one-shot int3 captures (not Detours hooks) to resolve internal Steam object pointers at runtime.

This module arms single-byte breakpoints at the entry of several Steam functions.  When each fires for the first time, the VEH handler records `RCX` (the `this` pointer) into a module-level variable, then restores the original byte and resumes execution normally.  The captured pointers are:

| Function | Captured into |
|---|---|
| `GetAppIDForCurrentPipe` | `g_steamEngine` |
| `GetAppDataFromAppInfo` | `g_pCAppInfoCache` |
| `MarkLicenseAsChanged` | `g_pCUser` |
| `GetPackageInfo` | `g_pCPackageInfo` |

`ProcessPendingLicenseUpdates`, `CUtlBufferEnsureCapacity`, and `CUtlMemoryGrow` are resolved without int3 (address-only).

`SteamCapture::NotifyLicenseChanged` uses the captured `g_pCUser` and resolved function pointers to push new ownership records into Steam's in-memory license tables and trigger an ownership refresh without restarting Steam.

---

### PacketRouter (`hooks/PacketRouter.cpp`)

Hooks `BBuildAndAsyncSendFrame` and `RecvPkt`.

Steam communicates with the Steam Network (CM servers) using a protobuf-over-TCP framing.  PacketRouter intercepts outgoing and incoming packet frames and replaces the content of specific message types:

- `FamilyGroupsClient.NotifyRunningApps` — replaces the running-app list so family-sharing session checks on the CM side see the correct owner rather than the borrower account.
- `Player.GetUserStats` and `ClientGetUserStats` — rewrite stats requests for Lua stats roots so achievements can load from LumaCore's stats SteamID pool.

Packet replacement uses a fixed-size ring-buffer pool to avoid heap allocation on the hot path.

Lua interface:

```lua
setStat(1234567)  -- manually mark app 1234567 as stats-managed
setStat(1234567, "76561198028121353")  -- optional advanced override
```

Numeric Lua filenames already mark that app as a stats root, so `Steam\config\stplug-in\1234567.lua` enables stats and achievements for app 1234567 without any `setStat` line. Body `addappid(...)` entries stay on the package, depot-key, ownership, and manifest paths only.

When no SteamID override is provided, LumaCore tries the built-in stats SteamID pool and remembers the first response that returns useful schema, stat, or achievement data.

---

### PackagePatch (`hooks/PackagePatch.cpp`)

Hooks `LoadPackage`, `CheckAppOwnership`, `GetSubscribedApps`, and `SendCallbackToPipe`.

- **`LoadPackage`**: intercepts the call for Package 0 (the free-to-play base package), checks the package vector by membership, and appends only Lua IDs that are missing. This avoids the old size-only proof that could leave a large Package 0 vector missing Lua apps and showing Purchase/Install.
- **`CheckAppOwnership`**: patches the returned `CAppOwnershipInfo` struct for apps present in the Lua config so they show as owned, released, and playable.  If the app is genuinely owned it is marked as such and excluded from future patching. This hook only answers ownership now; license refresh is handled by the normal package-change path.
- **`GetSubscribedApps`**: publishes only numeric Lua filename app IDs to Steam's library subscription query. Body `addappid(...)` IDs stay in the package, ownership, depot-key, and manifest paths so Steam doesn't try to build library cards for DLC or depot-only IDs.
- **`SendCallbackToPipe`**: intercepts `AppLicensesChanged` callbacks and forces `m_bReloadAll = true` so Steam fully refreshes its license state after package changes.

---

### LicenseHooks (`hooks/LicenseHooks.cpp`)

Detours `OptedInMask`, `IsCloudEnabledForApp`, native AutoCloud sync entrypoints, and `RequiresLegacyCDKey` against `steamclient64.dll`.

- **`OptedInMask`**: manual 480 route launches and dedicated Steam Stub auto launches swap controller-mask requests from 480 to the real appid. SteamStub auto keeps Steam's process tracking on 480 while game-facing controller identity resolves to the target app.
- **Cloud save gate**: Lua-managed apps that are not owned by the active account return `false` for Steam's cloud-enabled query and have native AutoCloud sync jobs stopped before upload/delete work starts. Owned games, family-shared games, and unmanaged games still use Steam's original behavior.
- **`RequiresLegacyCDKey`** — Steam asks the wrapper for a CD key on a small set of pre-2010 titles when ownership crosses certain code paths. For Lua-tracked appids the user has no real key, so the detour answers `false` and the prompt never fires. Without this hook those games refuse to launch.

DLC ownership / install / license-update / ownership-ticket queries (`BIsDlcEnabled`, `IsAppDlcInstalled`, `BUpdateLicenses`, `BUpdateAppOwnershipTicket`) are intentionally not detoured here. Steam already returns the right answer for Lua-tracked appids through the existing `CheckAppOwnership` patch, so detouring those is redundant and risks stack corruption on x64 fastcall when an argument count or type is even slightly off.

LumaCore does not redirect Steam Cloud files or touch save folders on disk. If a user already has saves split between account folders like `0` and their Steam account ID, back up both folders before launching the game again and move the wanted save manually.

---

### RuntimeCapture (`hooks/capture/RuntimeCapture.cpp`)

VEH-based captures and hooks used by game-launch routing.

- Arms a one-shot int3 on `CUser_SpawnProcess`.  When Steam is about to launch a game, the VEH fires and checks whether the launch should use a route. Manual `-onlinefix` still opts into the 480 route.
- Before selecting a route, validates the registry `AppTicket` against the active SteamID and target app ID. Known Steam Stub apps and route-accepted pre-spawn detections try to replace fallback target tickets with an app-7 forged target ticket before launch. If app 7 is missing, LumaCore keeps an existing target-valid fallback instead of deleting it, but it logs that fallback clearly and does not write the unsigned minimal ticket for those wrappers.
- SteamStub auto only activates from the known list or a high-confidence pre-spawn route signal such as `entry_bind_section`. Broad protection markers like `legacy_section`, `.xdata`, `.xpdata`, `.srdata`, `.arch`, OEP text, or generic wrapper text stay diagnostic-only and cannot route a game to 480 by themselves.
- Route-accepted Steam Stub launches use the dedicated `steamstub-auto` path: LumaCore rewrites only the launch `pGameID` from the real appid to 480, keeps CGameID/`SteamGameId` on 480 for Steam process tracking, patches only `SteamOverlayGameId` to the real appid, and resolves the real app internally for tickets/stats/achievements. If the ticket preflight fails, LumaCore logs `steamstub-ticket-failed`.
- Hooks `BuildSpawnEnvBlock` (via string XRef, since this function is only called at launch and not startup). Manual `-onlinefix` keeps the old overlay patch. Dedicated SteamStub auto keeps CGameID on 480 and patches only the overlay appid to the real app.
- SteamStub auto launch identity must not change again until logs verify the ownership-ticket reply shape: `IPC_REPLY_TAG`, fixed `pTicket` slot, signed total-size return value, and `piSignature = piAppId + 4` for forged tickets.
- Retries startup Package 0 injection after package-info capture, user capture, a longer post-hook retry window, and throttled SteamUI run-frame retries. Offline startup can still update the local package vector when Package 0 and vector growth are ready, even if Steam never reaches the user-license refresh path.
- Lua hot reload mutates Package 0 first, refreshes licenses only when the user object exists, then queues library UI touches/removals for SteamUI's run-frame hook. It does not dispatch app-overview changes from the package thread.
- Uses `GetAppDataFromAppInfo` captures from `SteamCapture` to resolve game names for rich-presence labelling.
- **Language sync for online-fix**: When a manual `-onlinefix` launch is detected, `SyncLanguageToSpacewar` reads the real game's ACF `UserConfig\language`, writes it into the Spacewar (480) ACF, and pushes a `UserAppConfig\480` binary blob into ConfigStore's UserLocal store. The `CConfigStore::FlushToDisk` hook in `DecryptionKeyHook.cpp` protects the ACF from Steam reverting it mid-session. The blob format mirrors what Steam itself writes when changing a game's language in Properties, so `GetCurrentGameLanguage()` sees the target language on the first launch after a Steam restart.

---

### RichPresence (`hooks/client/RichPresence.cpp`)

Patches `CMsgClientPersonaState` protobuf messages intercepted by PacketRouter.

Manual online-fix sessions can rewrite the local presence from 480 to the real app so friends see the intended game name. Dedicated SteamStub auto suppresses real-app rich presence and `GamesPlayed` names so Steam process tracking remains 480-only.

---

### StringFind (`patterns/StringFind.cpp`)

Implements the string cross-reference search used by the `_STR_D` hook macros.  Scans the `.rdata` section of a module for a target string, finds all code locations that reference it via RIP-relative `LEA`/`MOV` instructions, locates the enclosing function via `.pdata` RUNTIME_FUNCTION lookup, and returns the function entry point.

This is more update-proof for functions called only at game-launch time.  It is intentionally **not** used for hooks that fire during early Steam startup (e.g. `IPCBus`) — those resolve through the runtime pattern fetcher only, since the rva pin plus byte verification rules out the risk of the string residing in a helper function and resolving to the wrong address.

---

## Lua configuration format

SteaMidra writes `.lua` files to `Steam\config\stplug-in\<appid>.lua`.  LumaCore watches this directory and reloads files as they change.

### App and depot registration

```lua
addappid(1234567)
addappid(1001, 1, "0A1B2C3D4E5F6071820394A5B6C7D8E9")
```

`addappid(appId)` — registers ownership of appId without a depot key.
`addappid(depotId, 1, "hexkey")` — registers ownership and provides the AES-128 decryption key for depotId.

```lua
addtoken(1234567, 12345678901234567890)
```

`addtoken(appId, accessToken)` — registers a package access token for appId used during license validation.

### Manifest pinning

```lua
setManifestid(1001, "1234567890123456789")
```

Pins the manifest GID for depot 1001. LumaCore reports this GID when Steam asks for the active manifest.

```lua
pinInstalled(1234567)
```

Locks an app to its **installed** depot manifests, read from `appmanifest_<appid>.acf` (`InstalledDepots`, older ACFs `Depots`). Steam then treats the app as up to date even when a newer server manifest exists, so a pending game update can no longer gate the launch with a "no internet connection" error when the update network is unreachable: the installed build keeps playing, and updates for that game flow through SteaMidra instead of Steam. Existing mechanisms stay authoritative: explicit `setManifestid` pins, `skipManifestPin` depots, and the built-in auto-update depot list override it; genuinely owned/shared (non-Lua) apps are refused (`pinInstalled` is a no-op for them). Depots that appear only under `SharedDepots` are not pinned.

### App tickets and etickets

```lua
setAppticket(1234567, "base64encodedticketdata")
setEticket(1234567, "base64encodedeticketdata")
```

Inject pre-built AppTicket and EncryptedAppTicket blobs for appId. These flow through the credential store and are served by the IPC ticket handlers. Required for Denuvo-protected games.

### Eticket URL configuration

```lua
seteticketurl("https://example.com/api/eticket/{appid}")
```

Sets the URL template for on-demand eticket minting. `{appid}` is replaced with the requesting app's ID. The fetcher issues an HTTP GET and writes the returned blob into the credential store for Denuvo auth.

### Denuvo auth controls

```lua
forcedenuvo(1234567)
```

Forces Denuvo authorization for appId even when ProtectionScan misses the packer signature. Use when a game crashes with Denuvo error 012.

```lua
addprocess("game.exe", 1234567)
```

Maps a process name to an appId for match-by-exe when the process environment block doesn't contain a SteamAppId variable.

### Stats and achievements

```lua
setStat(1234567)
setStat(1234567, "76561198028121353")  -- optional advanced override
```

Numeric Lua filenames auto-enable stats and achievements for the filename app ID, so `1234567.lua` normally needs no stats line at all. Use `setStat(appId)` only for manual or non-filename cases. The two-argument form stays supported for old configs that need a specific SteamID, but normal configs should let LumaCore use its built-in stats SteamID pool.

### Manifest and key fetching

```lua
fetchManifestCode("1234567890123456789")
fetchManifestCodeEx("1234567890123456789", "base64data")
```

Fetches depot manifest content from the configured HTTP bridge URLs.

```lua
getCachedAppTicket(1234567)
getDecryptionKey(1234567)
```

Reads cached app ticket and depot decryption key from the Windows registry credential store.

### HTTP helpers

```lua
lcHttpGet("https://example.com/api/data")
lcHttpPost("https://example.com/api/submit", "payload")
```

General-purpose HTTP GET and POST from within Lua scripts. Host-gated to a hardcoded allowlist to prevent data exfiltration by malicious scripts.

---

## Remove this game (`hooks/ui/RemoveGame.cpp`)

Right-clicking a Lua-added game in the library gets an extra **Remove this
game** item. Unlike Steam's native *Uninstall* (which deletes files but keeps
the library entry at "Install"), this removes local content **and** drops the
card from the library entirely, plus purges the LumaCore-managed leftovers for
that app.

### Flow

1. `RemoveGame::PublishUiAssets()` — called from `SteamUI::CoreHook` at every
   startup. Writes `<Steam>\steamui\luma-removegame.js` (the menu script, with
   the tracked appids baked in) and `<Steam>\steamui\luma-apps.js` (the live
   appid list the script gates on).
   **It deliberately does not touch `steamui\index.html`.** Steam verifies the
   sizes of its own files at every start (`BVerifyInstalledFiles:
   steamui\index.html is N bytes, expected M`) and re-downloads the whole client
   package when one differs, so patching that file turned every launch into a
   client update. Delivery into the live UI happens over the CEF DevTools
   channel instead (`[dev] cef_debug_port`), which injects the script into the
   running document and re-injects on every load.
2. `luma-removegame.js` — appends a **Remove this game** entry to the library
   game context menu, for Lua-added games only. Host discovery is item-first:
   Steam renders every context-menu entry as `DIV.contextMenuItem` (readable
   class literal emitted next to the per-build CSS-module hash) and the
   `ContextMenu` wrapper takes those items as **direct children**, so the items'
   `parentElement` is what the entry is appended to. The entry is offered on
   the **top-level context menu only**: Steam mounts the "Manage" / "Add to"
   hover flyouts as separate panels after the main menu inside the overlay, and
   the script patches just the first menu wrapper in DOM order, so the item is
   never injected into submenus. Current builds emit
   neither `role="menu"` nor `role="menuitem"` for this menu, and
   `elementFromPoint()` at the click coordinates lands on the full-viewport
   `ContextMenuMouseOverlay` (the popup opens with a small gap from the
   cursor), so ARIA anchors and cursor hit-testing are both unusable. The entry
   is a clone of a plain sibling item with its label rewritten, which keeps
   Steam's own item styling. The right-clicked game is identified by the row's
   `data-appid`/`data-ds-appid` attribute (falling back to the appid inside the
   row's artwork URLs, `assets/steam/apps/<appid>/` or
   `steam/apps/<appid>/`, then to the `/library/app/<appid>` route).
   Gating on "Lua-added" comes from `/luma-apps.js`, a one-line script LumaCore
   rewrites whenever the tracked set changes; the script fetches it at every
   right-click and falls back to the list baked into `luma-removegame.js` at
   startup. On click it runs
   `SteamClient.Console.ExecCommand("app_uninstall <appid>")` on
   `window.opener` (the shared JS context; the library page's own SteamClient
   has no `.Console`). The console command dispatches inside steam.exe's
   steamui.dll, where LumaCore's AppUninstall hook intercepts never-installed
   Lua-added apps; `Installs.OpenUninstallWizard` is only a last-resort
   fallback because the native binding gates on install-manager membership
   and never reaches steam.exe for never-installed apps.
3. `RemoveGame::HandleRunFrame(pController)` — called from the
   `CSteamUIAppControllerRunFrame` hook. Tracks `AppStateFlags` per Lua-tracked
   library app (seeded on first sight; nothing purged at startup). When a
   tracked app transitions into `k_EAppStateUninstalled`, `PurgeApp()` runs:
   - deletes `HKCU\Software\Valve\Steam\Apps\<appid>` (AppTicket/SteamID/Installed)
   - parses `<LuaDir>\<appid>.lua` for `setManifestid(depot, "gid")` pairs and
     removes the matching `<SteamInstallPath>\depotcache\<depot>_<gid>.manifest`
     archive-bridge entries
   - best-effort removes `steamapps\shadercache\<appid>` leftovers
   - deletes `config\stplug-in\<appid>.lua` live (falls back to next-start
     deletion if the file is locked)
   - marks the app as explicitly removed so the overview path clears only its
     cached `Owned` bit after the license refresh
4. The live `.lua` deletion routes through `DirWatch` → `LuaLoader::UnloadFile`
   → `SteamCapture::RequestLicenseRefresh`, which drains on steamclient's main
   thread (`MarkLicenseAsChanged` + `ProcessPendingLicenseUpdates`) and queues
   the SteamUI removal/touch. `CSteamUIAppControllerRunFrame` emits the removal
   and the card disappears from the running library.

### Scope and guardrails

- **Lua-added games only.** The watcher iterates
  `LuaLoader::GetLibraryAppIds()`; owned/Steam-provided games are never
  touched (they would resurface on the next license refresh anyway).
- `UnloadFile` is deliberately **not** called from the watcher: Lua map
  mutations belong to the DirWatch monitor thread, and the RunFrame drain's
  `IsLuaTrackedApp` guard only passes once DirWatch actually drops the id.
- The menu item is present for every game, but the native purge only fires for
  Lua-tracked apps; on owned games the item behaves like Steam's own Uninstall.

## Configuration file (`lumacore.toml`)

Placed in the Steam installation directory.  SteaMidra writes this file during LumaCore setup.

```toml
[user]
steam_id = "76561198028121353"  # SteamID64 to spoof in GetSteamID responses
```

All other settings use built-in defaults.

## Logging

Logging is compiled in only for Debug builds (`LUMACORE_LOGGING_ENABLED` define).  Release builds compile all `LOG_*` macros to no-ops so there is no runtime overhead.

When enabled, logs are written to `Steam\lumacore\` alongside `LumaCore.dll`.  Each module writes to its own file:

| File | Module |
|---|---|
| `main.log` | Core init, Lua parsing, DLL loading, hook install events |
| `corein.log` | Bootstrap pipeline — build ID, diversion load, pattern priming |
| `ipc.log` | IPCBus + IpcDispatch — IPC handler registration and dispatch |
| `ipcrtr.log` | IPC router internal trace — per-packet command/pipe/interface logging |
| `usrcmd.log` | CmdUser — GetSteamID, ticket, and achievement callback handling |
| `package.log` | PackagePatch — CheckAppOwnership, LoadPackage, NotifyLicenseChanged |
| `license.log` | LicenseHooks - OptedInMask, cloud save gate, RequiresLegacyCDKey, ConfigStoreGetBinary |
| `decryptionkey.log` | DecryptionKeyHook — license decryption config interception |
| `auth.log` | DenuvoAuth — authorization window state, SteamID persistence |
| `eticket.log` | EticketFetcher — HTTP eticket minting calls |
| `manifest.log` | ManifestFetch — manifest download bridge HTTP steps |
| `manbnd.log` | ManifestBind — BuildDepotDependency hook events |
| `onlinefix.log` | OnlineFixInject — CreateProcess hook, payload injection events |
| `netpacket.log` | PacketRouter + handlers — protobuf frame interception and rewrite |
| `pktrt.log` | PacketRouter internal trace |
| `steamui.log` | SteamUI — MarkAppChange, RunFrame drain, queued library touch/removal |
| `achievement.log` | Achievement callback diagnostics |
| `misc.log` | Miscellaneous — pattern fetcher cache/network steps, VEH captures |
| `status.json` | Machine-readable snapshot: build id, package containment counts, hot-reload queue counts, hooks installed / missed |

The `pattern\` subdirectory next to these logs holds the cached `<sha>.toml` files the runtime fetcher uses. Files there are safe to delete; they get re-fetched on next launch.

Log level is controlled by `lumacore.toml` under `[log] level = "debug"` (default: `info`).

### Known-good SteamStub markers

Use these markers when reviewing a collected log folder. Match the route first, then check only the markers for that route.

For a healthy dedicated Steam Stub auto launch, the log set should show:

- `misc.log`: `steamStubRouteAccepted=true`. A diagnostic-only probe should show `routeAccepted=false` / `routeReason=diagnostic-only` and must not activate `SteamStubAuto`.
- `decryptionkey.log` / `main.log`: either user-local `apptickets\7` was read fresh, or a kept app-7 forged registry ticket is already present.
- `main.log`: `ticketSource=app7-forged sourceAppId=7`, with a forged physical size of `182` for the target app.
- `usrcmd.log`: the ownership-ticket reply uses `returnValue=178`, `piAppId=50`, and `piSignature=54` for the forged ticket.
- `ipc.log`: the game pipe resolves to the real app internally while raw env stays `SteamAppId=480`, `SteamGameId=480`, and `SteamOverlayGameId=<real appid>`.
- `pktrt.log`: SteamStub `GamesPlayed` stays on `480`, with no real-app leak or real game name.
- `gameprocess_log.txt`: Steam tracks the game PID under `480`; the latest run should not contain early `exit code 54` or `exit code 86`.

Manual `-onlinefix` is intentionally separate. It uses the older full online-fix route with payload injection and real game name exposure, so the log set should show `routeMode=manual-flag`, raw env `480/480/<real appid>`, GetAppID/packet rewrite proof, the manual packet patch, and a clean latest exit instead of SteamStub-only GamesPlayed hiding.
