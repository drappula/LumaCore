# Manifest hook ABI and retry evidence

Date: 2026-10-29. Static investigation for [ManifestAutoUpdater.md](ManifestAutoUpdater.md).

## Findings

- **Sixth argument is branch-name character pointer.** `const char*` fits observed
  byte/string use. Preserve original pointer, including null/empty distinction;
  copy worker context before returning. Null acceptance across every path remains
  unverified.
- **Return is 32-bit `EResult`-shaped value in EAX.** Use `std::int32_t`; return
  original result. BST's `__int64` declaration overstates observed return width.
- **Failed entries have removal path; pending entries differ.**
  `FlushManifestCache` removes terminal, unreferenced, clean entries. Pending
  entries are explicitly skipped. Release alone only decrements reference count.
- **30 seconds is update scheduling delay for particular errors, not cache TTL.**
  No-connection and timeout errors reach that delay. Fresh disk lookup still
  requires cache removal and another acquisition.
- **Empty-primary guard has caller-dependent consequences.** Config-refresh
  caller has clean false path. Download-job callers turn false into error 23,
  `Invalid content configuration`, then pause update. Bounded guard alone does
  not establish automatic recovery after appinfo returns.
- **Blocking safety remains unverified.** Acquisition participates in Steam's
  yielding job/coroutine machinery. No explicit lock brackets direct acquisition
  call sites examined; outer lock ownership and engine-thread impact remain
  unresolved.

## Scope and artifact identity

| Item | Value |
|---|---|
| Target | `C:\Program Files (x86)\Steam\steamclient64.dll` |
| Size | 26,547,864 bytes |
| SHA-256 | `253e0a11a4415b38c78a42f7bdd6ecc426455f06c1ba6453a48090df3142dbbc` |
| Architecture / preferred image base | PE x86-64 / `0x138000000` |
| Acquisition entry | VA `0x1384d9a20`, RVA `0x4d9a20` |
| Dependency entry | VA `0x1384d75d0`, RVA `0x4d75d0` |
| Static provider | REA 6.7.0, `execute_rizin_command`, installed Rizin CLI |
| Source references | BST `4747385bdc7c92fb422e63419a5093566b3bf626`; Aether `b71c9ad591e542f5dff1cf521c2ac94cccc92df9` |

Only read-only static commands used by this investigation: disassembly, string
reads, byte/table reads, bounded reference scans. No target execution, live
attach, process-memory edits, game downloads, or hook installation performed by
this investigation. Opened native target was closed before target-free Rizin
queries. Every selected Rizin record reports unchanged target digest.

Addresses are preferred-image VAs, not runtime addresses or portable offsets.
Names below are inferred roles unless corroborated by embedded strings. A matching
name in external pattern/source data does not establish exact C++ class identity.

### Retained artifacts

Paths under `C:\Users\mallusrgreat\AppData\Local\Temp\opencode\`:

- `lumacore-manifest-hook-static-evidence-20261029.json`: focused portable bundle,
  40 complete Rizin records, 1,495,941 bytes. SHA-256:
  `c21d51cc52a75d97f74b0861e9c1f3dc6764b2a4753672181a354e0880b1d35e`.
- `lumacore-manifest-hook-static-evidence-selection-20261029.json`: exact Evidence
  aliases, source-export digest, selection provenance.
- `select-lumacore-manifest-static-evidence-20261029.cjs`: selection script.
  Preserves original complete records and their IDs; does not read Steam binary.
- `lumacore-manifest-hook-abi-retry-ledger-20261029.json`: raw shared-session
  export. Shared ledger includes unrelated observations from other work; only
  exact static records selected above support this report.
- `lumacore-manifest-bst-evidence-20261029.json`: original supplied evidence.

Focused bundle passed REA `import_evidence_bundle` validation. `E01` etc. below
refer to full IDs in final evidence index. Unresolved questions are recorded here;
empty bundle `unknowns` collection is not claim of complete verification.

## 1. ABI and branch semantics

### Observed machine interface

At entry, let `S` be original RSP before callee prologue. Prologue pushes five
registers and reserves `0x40`, leaving RSP at `S - 0x68`.

| Argument | Entry location | Observed use | Declaration |
|---|---|---|---|
| 1 | RCX | Saved in R14; owns manifest tree at `+0x48`; caller supplies engine object plus `0x1350` | `void* applicationManager` |
| 2 | RDX | Saved in R13; downstream manager at `+0x17d0` | `void* user` |
| 3 | R8D | Saved in R12D; passed as app ID to manifest request | `std::uint32_t appId` |
| 4 | R9D | Saved in R15D; path/manifest constructor depot ID | `std::uint32_t depotId` |
| 5 | `[S+0x28]` | Loaded from `[rsp+0x90]`; full 64-bit tree key and manifest GID | `std::uint64_t manifestGid` |
| 6 | `[S+0x30]` | Loaded from `[rsp+0x98]`; passed as fifth argument of `0x13869ab30` | `const char* branch` |
| Return | EAX | Reads/writes four-byte result field at cached entry `+0x14` | `std::int32_t` |

`E01`, `P1`, `P2` establish register flow and every return path. App/depot
signedness cannot be recovered from register copies alone; unsigned types preserve
all 32 bits and match ID use. No hidden structure-result pointer appears.

Arg1's role is application-level cache owner, **not** downstream
`CDepotDownloadMgr` at arg2 plus `0x17d0`. Callback diagnostic identifies
`CApplicationManager::OnDepotManifestReceived`. Keep both opaque in hook.

### Sixth argument: answered at string/branch-role level

`0x13869ab30` is corroborated by embedded diagnostic
`CDepotDownloadMgr::BYldRequestDepotManifest(App: %d, Depot: %d, Manifest: %llu, branch: %s): Failed to get manifest request code, '%s'`.

Observed flow (`E02`–`E05`, `E09`, `E14`):

1. Original sixth argument becomes RBX at `0x13869abba`.
2. `0x13869abd4` compares it to `"local"` using imported `V_strnicmp`.
   Equal branch skips `0x13869e650` request-code acquisition; request code stays
   zero on that path. This alone does not establish all local-content behavior.
3. Otherwise pointer passes unchanged into `0x13869e650`. At
   `0x13869e6d3`–`0x13869e752`, non-null, nonempty bytes are copied into request
   string storage. `0x1391672f0` length scan and string copy confirm character
   data, not pointer-to-C++-string-object.
4. `0x13869e7ae` compares branch to `"public"`. Non-public branch can trigger
   lookup of `Software\Valve\Steam\Apps\%d\betahash_%s` through `0x1384d4ba0`.
   Retrieved 32-byte value is encoded separately and put into second request
   string field. Branch is branch name, not password/hash itself.
5. `0x13869e92a` names service
   `ContentServerDirectory.GetManifestRequestCode#1`. Repository schema
   `source/proto/steam_messages.proto:204-209` independently names `app_branch`
   and separate `branch_password_hash`.
6. After initiation succeeds, `0x13869ac66` copies branch with
   `0x138cfd760`, whose profile string is `CUtlString::SetValue`. Request map
   retains owned copy. Downstream callback pointer is separate sixth argument
   of `0x13869ab30`, supplied from acquisition's original RCX.

Normal update path obtains branch from config key `betakey`, copies it, and
passes character pointer. Null string-storage pointer becomes empty literal
`0x13919960c` in inspected callers. Workshop path explicitly supplies `"public"`.
Case-insensitive comparisons do not authorize hook to alter original case.

**Unknown:** complete accepted branch vocabulary, maximum length, encoding beyond
observed byte strings, behavior of imported `V_strnicmp` on null, and pointer
lifetime for every indirect caller. No evidence supports converting null to
`"public"` on original call. No live argument capture performed.

### Recommended declaration and preservation contract

Windows x64 declaration consistent with observed ABI:

```cpp
using YldLoadDepotManifest_t = std::int32_t (__fastcall*)(
    void* applicationManager,
    void* user,
    std::uint32_t appId,
    std::uint32_t depotId,
    std::uint64_t manifestGid,
    const char* branch);

LM_HOOK(YldLoadDepotManifest, std::int32_t,
        void* applicationManager, void* user,
        std::uint32_t appId, std::uint32_t depotId,
        std::uint64_t manifestGid, const char* branch)
{
    // Submit/join using copied IDs and bounded owned branch context.
    // Additional wait requires separate monotonic caller deadline.
    return oYldLoadDepotManifest(applicationManager, user, appId,
                                depotId, manifestGid, branch);
}
```

This is ABI recommendation, **not live-validated detour**. `__fastcall` matches
`LM_HOOK` spelling; Windows x64 uses unified register calling convention.

- Preserve all six arguments exactly on every original invocation. Do not
  synthesize result 1, replace GID, call original twice, or call it from worker.
- Do not use `bool` return: `1`, `3`, `16`, `22`, and other `EResult` values differ.
  Both EAX return instructions zero upper RAX bits naturally. No 64-bit result
  semantics were observed.
- Copy branch on caller while borrowed storage is valid, with bounded,
  fault-contained reading and owned storage. Reject unavailable/overlong branch
  context for branch-sensitive routing rather than truncating into another
  branch. Original still gets original pointer. Exact copy cap is design choice,
  not recovered Steam ABI limit.
- Workers retain no Steam pointer, string view, or stack address. Preserve
  absent/empty branch distinction in metadata if routing needs it. Do not log
  borrowed branch through unbounded formatter.
- Do not let acquisition-layer exceptions skip original. Installing detour,
  unload synchronization, reentrancy, and deadline accuracy require live checks.

## 2. In-memory cache, release, and retry

### Observed cache layout and transitions

Layout below describes this build only; **not permission to mutate it**.

| Location | Observed meaning |
|---|---|
| Manager `+0x48` | Tree/map storage; root index at `+0x60`, node base at `+0x78` |
| Node stride `0x20`, `+0x10` | 64-bit manifest GID key |
| Node `+0x18` | Cached-entry pointer |
| Entry size `0x18`, `+0x00` | Reference count, initialized zero |
| Entry `+0x08` | Manifest object pointer, initialized null |
| Entry `+0x10` | Dirty/needs-publication flag, initialized zero; interpretation inferred from writer and flush |
| Entry `+0x14` | Four-byte result, initialized 22 (`Pending`) |

Search compares **GID only**, not app/depot/branch. RTTI string also describes
`CUtlMap<unsigned __int64, CCachedContentManifest*>` (`E38`). External worker
coalescing by `(depotId, gid)` remains separate design.

Observed transitions (`E01`, `E06`, `E07`):

- Existing non-null entry returns cached result at `0x1384d9ad8`, before any
  filesystem call. No age, retry counter, or disk recheck on that fast path.
- Fresh entry checks root `depotcache`, parses file, compares GID. Local success
  stores manifest pointer and result 1. Failed local parse/GID check deletes
  corrupt file through original Steam path.
- Missing pointer invokes downstream network initiation. False stores result 3
  (`No Connection`); true leaves result pending until completion.
- `0x1384e3070` completion callback accepts updates only while cached result is
  22. Success transfers manifest pointer, sets dirty flag and result 1. Failure
  stores incoming result. A terminal entry receiving another completion takes
  `invalid manifest state` diagnostic path.
- `0x1384ed3e0` calls acquisition, finds entry, then waits while result is 22.
  On successful result with non-null manifest it increments refcount at
  `0x1384ed54a`, handles decryption/publication, and returns manifest pointer.
  Other terminal results return null. This function is not acquisition hook's
  return type.

Result names are corroborated by binary `EResult` string table (`E09`, `E22`,
`E33`): `1 = OK`, `3 = No Connection`, `16 = Timeout`, `22 = Pending`.

### Release is not eviction

`0x1384e3e50(manager, gid)` finds cached entry, asserts reference count > 0, then
decrements it at `0x1384e3ef1`. It neither erases map entry nor retries anything.
Failed/pending acquisition never incremented refcount, so calling release on
those entries is not valid recovery. (`E06`, `E07`)

`0x1384d9e30` has profile name `CUserAppManager::FlushManifestCache`, despite
observed callers passing application-level manager. Its sweep skips entries when:

- result is 22 (`0x1384d9eca`–`0x1384d9ece`);
- reference count is positive (`0x1384d9ed4`–`0x1384d9ed7`);
- dirty byte is nonzero (`0x1384d9edd`–`0x1384d9ee1`).

Otherwise it destroys optional manifest, frees entry, and unlinks tree node
(`0x1384d9ee7`–`0x1384d9f8b`). A clean failed entry created with zero references
qualifies. **Pending entry does not qualify even with zero references.** (`E06`)

### Concrete cleanup chain

`0x13851c0a0(mapping, flag)` releases held manifests. When second argument is
false, it calls global flush at `0x13851c135`, even when mapping contained no
manifest pointers. True suppresses flush. (`E08`)

`0x1385e0e10(contentContext)` calls that helper with false for both active and
target mappings at `0x1385e0f4b` and `0x1385e0f59`. It holds its own critical
section at `contentContext + 0x888` from `0x1385e0e4e` until `0x1385e12a1`.
That is **cleanup lock**, not proof of lock ownership during acquisition.
(`E09`–`E11`)

Observed update-job chain links acquisition and cleanup:

```text
CAppUpdateDepotsJob constructor (0x138564e90)
  creates CAppUpdateContext, vtable 0x1392a5b30
job body 0x138567130 calls 0x13856afe0
  context vtable +0x10: 0x13856a8e0 builds dependency
  context vtable +0x18: 0x13856a590 acquires selected manifests
  0x1385e4b20 calls 0x1385df370, which calls 0x1384d9a20
job completion loops contexts at 0x138567460
  context vtable +0x08: 0x138567ea0
  tail at 0x138568028 calls 0x1385e0e10
  0x13851c0a0(false) releases held references, flushes terminal clean entries
```

This block describes static call relationships, not observed runtime execution.
Constructor assignment, tables, calls, and cleanup branch are
corroborated in `E14`, `E20`–`E23`, `E28`. No new Steam entry is directly mutated
by proposed acquisition module.

Other flush callers found: app-state load, library-state rebuild, app-running
false path, engine cleanup, and mapping cleanup (`E08`, `E36`, `E37`). These
events are not interchangeable with per-request retry.

### Two different pending waits

1. `0x1384ed3e0` polls through `BYieldingWaitTimeWithLimit` at `0x138d13560`,
   with 50,000 microseconds per yield and 120,000,000 microseconds limit. If wait
   returns false, **it writes result 16 into cached entry** (`0x1384ed4d6`).
   Callback later arriving sees terminal-state check. (`E07`, `E26`, `E27`)
2. Content-update `0x1385de2c0` polls result through `0x1384d98f0`. It uses
   `csecManifestDownloadTimeout`, default `"120"` registered at `0x1380b64d0`.
   This is inactivity-style limit: observed progress comparison can reset its
   start timestamp at `0x1385de468`–`0x1385de46f`. On wait failure it reports
   app-update error 7, checks cancellation, clears context's pending vector and
   returns false. **That timeout path does not write terminal result into global
   manifest entry.** (`E07`, `E28`)

Thus content-context timeout followed by cleanup can leave global entry pending.
The 120-second value is not universal wall-clock guarantee or cache TTL.

### Downstream requests and cancellation

Downstream network manager has separate request tree at `+0x230`, keyed by
depot/GID; callback handler lives in node `+0x40`. Acquisition registers its
application manager as callback handler, not content context. (`E02`, `E14`)

Cleanup calls `0x13869d7f0(user+0x17d0, contentContext)` before entering cleanup
lock. This helper removes only requests whose callback pointer equals supplied
owner. It can notify request processor with result 52 (`Cancelled`). Pointer
equality means this alone does **not** prove cancellation of application-owned
manifest request registered by acquisition. (`E09`, `E10`)

Additional static network lifecycle (`E29`–`E31`):

- `0x138686c90` decreases processor outstanding-manifest count and records
  failures in `m_mapFailedManifestRequests` at processor `+0x1f0`.
- `0x1386a2060` completion dispatcher finds downstream request. Success calls
  owner vtable `+0x08`, then removes request via `0x1386a4ce0`.
- On failure, dispatcher checks processor states and recorded failures. It can
  retain request for another processor; terminal branch at `0x1386a2621` calls
  owner with failure, removes downstream request, then clears relevant processor
  failure-map entries. Timeout also reaches `manifest timeout` diagnostic.

Exact all-processors terminal predicate and every later retry/cancellation path
remain partially traced. No static guarantee that every pending entry eventually
gets terminal callback. Publishing file does not itself signal either cache.

### Update-error scheduling

`0x1384d9970` maps manifest `EResult` into `EAppUpdateError`. Job completion
passes stored update error to `0x1384e2ca0`; byte dispatch table at `0x1384e2fd0`
selects behavior. (`E12`–`E15`, `E22`)

| Condition | Update error | Finish behavior observed |
|---|---:|---|
| Manifest result 3 | 6, `No connection` | `0x1384e2d91`: passes 30 to scheduling helper `0x13851c470` |
| Manifest result 16 / content wait timeout | 7, `Connection timeout` | Same 30-second delay field |
| Manifest result 9 or 15 in content wait | 24, `Manifest unavailable` | `0x1384e2d82`: passes 300 |
| `BuildDepotDependency(false)` in download context | 23, `Invalid content configuration` | `0x1384e2da0`: set state bit `0x200`, clear `0x08`; no 30/300 delay branch |

Scheduling helper writes current seconds clock plus delay into app `+0x28` and
clears dirty/persisted marker byte `+0x35`. Repository enum names `0x200` as
`k_EAppStateUpdatePaused`, `0x08` as `k_EAppStateUpdateQueued`.

**Inference:** terminal manifest failure, cleanup/flush, then later update attempt
can create fresh disk lookup. **Unknown:** actual next-attempt dispatch timing,
UI cancel/resume sequencing, all shared consumers, and recovery while global
entry stays pending. A 30-second job delay is evidence for scheduling policy,
not proof that root-depotcache publication automatically heals every failure.

## 3. Caller and lock context

Three direct calls to acquisition found in bounded `.text` scans (`E16`, `E32`):

| Site | Caller / behavior |
|---|---|
| `0x1384ed416` | `0x1384ed3e0`, blocking manifest getter; uses yielding job wait after acquisition |
| `0x138556550` | `0x1385564d0`, backup-path pre-acquire; ignores acquisition result, later builds mapping |
| `0x1385df485` | `0x1385df370`, content-update context; non-OK result adds GID to pending vector |

Getter's two direct callers include normal depot mapping (`0x13851ba9d`) and
Workshop mapping (`0x13851be18`, literal `"public"`). Static Workshop reachability
is established; successful live Workshop acquisition is not. (`E18`)

No `EnterCriticalSection`, SRW acquisition, or explicit job-lock acquisition
appears in acquisition's complete body or immediate direct-call setup. Acquiring,
reading, and incrementing cached fields use ordinary loads/stores. That supports
**inference of externally serialized/job-context use**, not thread safety.

Wait helper names, `g_pJobCur` assertions, and microsecond scheduler identify
cooperative job execution. Blocking OS wait inside
hook is not equivalent to Steam yielding. Five-second worker wait can delay other
jobs on same engine thread even if worker does no Steam calls. Original also does
synchronous file parsing before network continuation. (`E07`, `E26`, `E27`)

Bounded scan for direct calls to recognized job-lock helpers in
`[0x138560000, 0x138570000)` returned none (`E35`). Indirect lock calls and outer
engine locks remain unproven. Cleanup's critical section is positively observed,
but is downstream of acquisition, not bracket around it.

**Required live gate:** capture caller stack/thread/job identity and held locks
for install, update, verify, beta, shared-depot and Workshop calls. Measure
additional hook wait with engine/UI progress and shutdown. Workers must never
call Steam or require locks potentially held by caller. Static work does not
approve five-second blocking budget for rollout.

## 4. `BuildDepotDependency(false)` and empty-primary guard

Entry `0x1384d75d0` corroborated by profile string
`CUserAppManager::BuildDepotDependency` and hash-matched local pattern file.
Eight-argument source declaration agrees with register/stack uses; result exits
through `movzx eax, dil` at `0x1384d875b`. (`E02`, `E25`, `E34`)

### Config-refresh caller: clean rejection

Current caller begins `0x138517cf0`, not BST's older `0x138517140` address.
At `0x138517eba` it passes stack primary/shared vectors and local BuildID/fallback
outputs. False branches immediately at `0x138517ec1` to `0x1385185e2`:

- zero return flag;
- free temporary shared/primary storage;
- `movzx eax, bl` and return through `0x138517dea`.

It bypasses beta fallback handling, shared-depot reconciliation (`0x138520190`),
primary comparison/update-marking, and later BuildID assignment. Existing stored
primary vector `app+0xc0` / count `+0xd0` is read on success path; failed caller
does not install supplied empty output. Original function may already have
updated output BuildID/fallback fields or performed helpers; post-call false is
not transaction rollback of all original effects. (`E17`–`E19`, `E24`, `E25`)

This confirms caller's clean rejection path. It does not prove historical
instant-complete symptom on this build or guarantee another refresh pass.

### Other direct callers

Six sites found (`E16`, `E32`):

| Call site | False handling observed |
|---|---|
| `0x1384db02d` | Frees temporary vectors, continues outer enumeration at `0x1384dadbc` |
| `0x1384db34f` | Skips dependency-derived append loop; frees temporary vectors, continues another collection helper |
| `0x1384de0af` | Sets false result and cleans up vectors/config |
| `0x138517eba` | Config-refresh clean false return described above |
| `0x138566bb1` | Reports update error 23 with `Failed building depot dependency`, cleans temporary shared vector |
| `0x13856aa68` | Normal update-context preparation reports same error 23, then cleanup |

For normal `CAppUpdateDepotsJob`, virtual preparation call at `0x13856b074`
targets `0x13856a8e0`. False sets error through job interface. Before acquisition
phase, job checks error at `0x13856b096`–`0x13856b09a`; it can skip phase entirely.
Completion still invokes context cleanup, then finish handler pauses on error 23.
Returning true from outer job only reports job handled; it does not erase stored
update error. (`E14`, `E20`–`E23`, `E28`)

**Design consequence:** scope guard to managed app known to need primary depots,
with recent successful primary list or explicit declarations and bounded lifetime
per app/config revision. Nonempty shared redistributable list must not mask empty
primary. Genuine depotless/shared-only or changed apps need bounded escape.
Do not claim automatic recovery solely because guard expires: paused download job
may not call dependency hook again. Required rollout test must demonstrate renewed
refresh/acquisition, or targeted supported retry integration must supply it.

No guard source changes made in this investigation. Plan's caller-validation and
PICS-refresh acceptance gate remains unverified live.

## 5. Source comparison

### BetterSteamTools

`../BetterSteamTools/src/Hook/Hooks_Manifest.cpp:112-237`:

- six-argument hook uses `__int64` return, `const char* branch`, synchronous
  `EnsureCached` before original;
- empty-list guard runs only after successful original and tests primary only;
- source comments describe historical PICS transitions and older caller address.

Current binary supports branch-pointer shape and clean config-refresh rejection,
but return width is 32-bit and download-job failure handling is stricter than
comment's general next-pass claim. Historical source comments are not live proof
for recorded DLL.

### Aether

`../Aether/AetherDLL/AetherCore/hooks/steamclient/DepotHooks.cpp:120-160` visits
primary and shared vectors regardless of explicit pin, then enqueues acquisition.
It does not hook this lower acquire function. Its comment that Steam retries pick
up late files is conditional on fresh acquisition/cache lifecycle above.

`network/ManifestFetch.cpp:285-419` has backoff values 30/60/120/300/600/900,
but worker waits for nonempty queue. `nextEligible` gates later
`EnsureManifestAvailable`/`EnqueueProactive` calls; worker does not autonomously
enqueue next attempt on timer. Source is useful lifecycle reference, not evidence
of self-scheduled retries. Plan's independent worker timer remains needed.

## 6. Verification status

| Investigation question | Status |
|---|---|
| Six-argument register/stack ABI and return width | Answered statically; live unverified |
| Sixth argument's branch-name/string role | Answered statically; null contract, cap and complete vocabulary unknown |
| Safe pointer preservation recommendation | Answered as design contract; runtime lifetime checks unverified |
| Immediate caller context and cooperative waits | Answered statically |
| Full caller lock ownership / safe wait budget | Partially answered; live unverified |
| Terminal-entry release/flush chain | Answered statically for traced update-job path |
| Pending cancellation / guaranteed automatic reacquisition | Partially answered; unresolved live |
| `BuildDepotDependency(false)` caller consequences | Answered statically for six direct sites |
| Bounded guard plus restored appinfo resumes automatically | Unverified; error-23 pause must be covered |

### Full plan acceptance checks remain unverified here

No checkbox in `ManifestAutoUpdater.md` is completed by this report. All eight
required behavioral groups remain **UNVERIFIED** by this static investigation:

1. **Fresh acquire:** exact root-cache manifest consumed, no manifest-code/CDN
   request for acquisition, game content update completes.
2. **Late publication:** stub exceeds caller budget; pending/failure published
   later; ordinary retry and cancel/resume produce traced fresh acquisition.
3. **Deadline/concurrency:** one job per key; joining callers; slow DNS, trickled
   bodies, disk stalls, queue saturation, fallback, cancellation and unload.
4. **Content/filesystem:** raw/ZIP identity; corrupt files; malformed sections and
   varints; truncation/size limits; ZIP traversal/duplicates; Unicode paths;
   concurrent publication; >8 MiB manifest; config-only cache copied to root.
5. **Sources/quota:** misses and transient failures reach fallback; missing keys,
   401/429, stale bundle, two-process reservations, timeout charges, key rotation
   and reset handling.
6. **Update policy:** install/update/verify; pin/toggle/reload; owned/family/shared
   apps and depots; DLC; beta/language; new depot; unknown parents; Steam alone
   commits installed/build state.
7. **PICS refresh:** nonempty primary, transient empty primary, restored primary;
   unrelated shared redistributable; genuine depotless/shared-only apps; no false
   completion and no permanent pause.
8. **Compatibility:** missing pattern; bypassed service hook; disabled acquisition;
   custom legacy URLs; SFF closed; restart; offline local hit; degraded coverage.

Additional live observations needed: original argument/return trace before and
after detour; all active Steam locks; entry result/refcount/dirty transition
timing; downstream callback owner and pending terminalization; cleanup before
next retry; error-23 pause handling; chunk-download and launch success.

### Coverage limitations

- Rizin reference scans covered `.text` from `0x138001000` to `0x13918c000`, plus
  file-backed tail to `0x13918c600`. They recover decoded direct sites, not all
  function-pointer/virtual callers. Negative scans are bounded.
- Some exploratory reads began inside instructions; some long `pd` reads showed
  block-boundary decode artifacts. Conclusions cite aligned corrected reads.
  `E01` and `E07` preserve complete acquisition/getter/wait/release bodies.
  `E02` includes malformed exploratory lines outside relied-on branch evidence;
  corrected windows are in `E03`, `E09`, `E14`, `E07`.
- Two exploratory calls timed out, retaining partial IDs
  `ev_100c5a2e7362cdfd742dc502c2ad53e9ea6a6482b79d449f5773425bc25538ba`
  and `ev_d856d8b77920c61633abf5a90ea372ce7b39208e7e1e14fff1a96aa64abf8589`.
  Focused bundle excludes both. Relevant ranges were subsequently read completely.
- Rizin warns automatic string scanning skips oversized `.text` region. Explicit
  address reads and reference searches still ran; whole-image string completeness
  is not claimed. Provider version was not reliably probed.
- No recovered pseudocode is claimed as original source. No target instruction
  or embedded assertion was executed. Strings are evidence data.

## Evidence index

Full IDs below are retained in focused bundle. Short aliases are report-local.

| Alias | Evidence ID | Main coverage |
|---|---|---|
| P1 | `ev_c6e8c4bba81644b16d3829c68950f89de44c97adaae5828b473ed0f6af874114` | Supplied acquisition/path/caller windows |
| P2 | `ev_e7fa862b886ad3253b95be1a7ec9aa40cc36dc589894a9d4023bd83cebbf76ce` | Supplied fresh-local/network/result flow |
| E01 | `ev_78412875ddc241e19e5f84b9c41aba49a7ed98fc02814793e705a7f44a4e9866` | Complete acquisition, direct callers, argument preservation |
| E02 | `ev_649df718b0c26dad0772da7faa8daf3b3ca4b378cfc2404bb9147b55de257d99` | Branch request, getter, dependency entry |
| E03 | `ev_ecb51e20dbe7809b2eb9b620e0e829be4894ea754dedb283c9d79d9c75f5bc55` | Request branch field, corrected branch/getter windows |
| E04 | `ev_4b8a33dd2230624199397d07871b30347a865975cb69f51b858d940013f36a4e` | Public/beta branch handling, copied branch in content context |
| E05 | `ev_c3d2728a28cc3d7790cf8ab1c970388a89d7af152aad500d84597b9f35b03c74` | Caller branch setup, local load, `CUtlString::SetValue` |
| E06 | `ev_9b1f3db3d8df8531db155a6c26be289a99f34d9f0db08a9744fbabe8040cd4c7` | Flush eligibility/unlink, completion callback, release |
| E07 | `ev_73b959e60f5f7d31d72678c827cb8f599569fb91465615337772772f246ba653` | Complete getter, content pending wait, release |
| E08 | `ev_b0380ebafab1a06a131547c6776cef518fb94c2650ec79e7ae9828878d5056d0` | Mapping cleanup and five flush-caller contexts |
| E09 | `ev_83dc3441cc15b0022e41d3abcbd216c0062716a1061a987e3dbf6378bc46c075` | Cleanup lock, cancellation-owner comparison, beta-hash lookup, EResult naming |
| E10 | `ev_0fe0b9a529a3c5d6085da36d480ccaea620546576b4137abf77d4414b376763a` | Owner-scoped removal, cancellation result, cleanup unlock |
| E11 | `ev_8f45f8bd368955c1e9ec4c39a37058460c4e150d5475c82971a3eacba1c74abd` | Active/target release-flush, backup/uninstall cleanup contexts |
| E12 | `ev_e1a57bdb2d091ee975fdf31096b57c83dfe1dd391336c12bfceca275c99ae81c` | Update finish dispatch, 30/300/default actions |
| E13 | `ev_e4b6128448d51f2cc3a66ed52c6913aa4705359def0b777ef54c92aef4500fd2` | Dispatch-table bytes, delay setter, EResult-to-update mapping |
| E14 | `ev_f50af11b7dda706e886c18f6ee0278b27a462b548d34f35ebda79a868eb8b3e4` | Update context construction/vtable, conversion table, branch and callback separation |
| E15 | `ev_4eceeb72e2ce2db1204032199c06996cf61908ac8f0066586e875b7ff911b0c4` | Update error names and finish actions |
| E16 | `ev_2be0431dca7355e41c986fc8b58d8a4c2cb4fcf84a8be518b4dc5b605c3fd881` | Direct acquisition/dependency/getter reference scans |
| E17 | `ev_88c10af32015d0ef51f198d60b42eef1690a6ec83b9fe09642922b6cc74c4ee2` | Six dependency-call result branches |
| E18 | `ev_c9f428a7acfdeaed4e7ad0ca9f6950398b7eb2f9f2227720792b8841ce251d38` | Config false cleanup, normal/Workshop mapping getter callers |
| E19 | `ev_c09778478e126326f663af68198153ca94287404085a183b2ab53900425b7a4e` | Aligned dependency caller setup and false cleanup paths |
| E20 | `ev_e5eb4243a43d201343855f9fe282e76c7dfe9585eead05acb27c25bec40e6b74` | Context vtable, update job body and cleanup sequencing |
| E21 | `ev_b84fe05e07d3d4b8f2b5cc1fbe6f3a0fed205391f3049a8a6ab06d3ab4f6fbb0` | Preparation/acquisition virtual phases, error checks |
| E22 | `ev_da9dfe79a6c0cd7b08a33f52df75077c6d341ff42d7c327fd3fa7d2493d13f33` | Job completion invokes cleanup, error cancellation, EResult strings |
| E23 | `ev_8179fa95e969a1ad37b385af6fb03229da6e86822fea34ef13c25e4a9e20db0b` | Context completion and error setter |
| E24 | `ev_c9ec2cb1c47dbd98a687b5a0eeea36bee437d8b1d57a98a133ac1d8f2590bd96` | Full config-refresh caller disassembly |
| E25 | `ev_f4284d73aa36557d0415c853d7608d3b24bfa0691798e5535c555a605250ce69` | Dependency return, shared reconciliation, cleanup |
| E26 | `ev_6ce5aafc847bf9d9149e0be6121ef7e3b15c9cfc9ea47e46927939c0a32765d6` | `BYieldingWaitTimeWithLimit` and job wait implementation |
| E27 | `ev_78fec5f310aa2e4d55ab85a7bcfdcbab1f187bbb7bce843c405ba3642c116ee1` | Microsecond scheduler, backup call chain, state updates |
| E28 | `ev_b8febb9709bc6edf63db17342f80a3e39daaeb540ffe58df57b1400a3e0b9352` | Update destructors/cleanup and 120-second default registration |
| E29 | `ev_32ed133ad38af6f66bc3770e84bc1f88db0d70844959b18b023db10096518032` | Terminal failure callback, downstream request/failure-map removal |
| E30 | `ev_d9c45049b6f787e6e6a03937a24d94fdfc16e3873fb29ed7ca20e08931a1adfa` | Timeout diagnostic, processor failure bookkeeping |
| E31 | `ev_0335e0e24315b8fc21bb741095e079174c289e920fb72b62570669c541ff4584` | Dispatcher success/failure split and processor selection |
| E32 | `ev_8f2afa1d2ca9ddeb64991c8e3a91c55133cebb9ba479b0dff0cc2bf42abcdf33` | File-backed `.text` tail reference scan and section bounds |
| E33 | `ev_40c84b8d0a401668e0d67a65f08ce51c4493aa69618a666d2718d143ac90b8f3` | Dependency BuildID/fallback output writes and result table |
| E34 | `ev_3d4aacfe26a030536cc3822836f085f5418319d34326c981a1d64beba79aee57` | Dependency body, helper calls and stack argument uses |
| E35 | `ev_c3cea2e66c0e60472bcac3fcaaea2da8b089c402bdb882193c2bdbc7e2204d50` | Bounded negative direct job-lock-helper scan |
| E36 | `ev_7f80407e6e4863716b8ef84545f2321d851e7228210162c173424e1fd5f3e08d` | Flush/release/content-wait direct references |
| E37 | `ev_f9c8d8f237dea0c1951606d839b486e6fd60b95fc8567e8f75aee0c01aa93a20` | Mapping cleanup and config-refresh references |
| E38 | `ev_f7c99fdd66eabe7e41f612d57bb53cd6aeada9816b36634111822c7e5199c745` | Cached-manifest RTTI, timeout variable and failure strings |
