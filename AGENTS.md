# AGENTS.md

Windows x64 C++20 DLL suite that hooks the Steam client for SteaMidra. Four
outputs, all required in both configs: `LumaCore.dll` (hook layer),
`LumaCorePayload.dll` (injected into online-fix game processes and
steamwebhelper), `xinput1_4.dll` and `version.dll` (loader proxies placed next
to `steam.exe`).

## Build

```bat
build.bat --no-pause                 :: clean + Release
build.bat --no-pause --release-only  :: clean + Release (explicit)
build.bat --no-pause --debug-only
```

Equivalent direct CMake:

```powershell
cmake -S source -B build -A x64
cmake --build build --config Release --parallel
```

- `build.bat` wipes `build/` by default and copies DLLs to `Releases/<Config>/`.
  CMake-direct builds leave them in `build/<Config>/`.
- First configure fetches deps through git into `.deps/` (pinned by
  `source/cmake/LcFetchCache.cmake`), so network is required once.
- CMake 4 + protobuf 3.15 need `CMAKE_POLICY_VERSION_MINIMUM=3.5` (build.bat
  sets it); CI pins CMake 3.31 for the same reason.
- Ninja Multi-Config is only chosen when `ninja` and `cl` are both on PATH.

## Tests

Test targets are OFF by default and `build.bat` never enables them. Configure
with the flags, build, then ctest:

```powershell
cmake -S source -B build -A x64 -DLUMACORE_MANIFEST_TESTS=ON -DLUMACORE_STEAMUI_TESTS=ON -DLUMACORE_UNIT_TESTS=ON
cmake --build build --config Debug --parallel
ctest --test-dir build -C Debug --output-on-failure
ctest --test-dir build -C Debug -R ManifestSettings --output-on-failure   # one test
node --test source/tests/ManifestRetry.test.cjs
```

- Test binaries are in `build/Debug/` (and `build/Release/` after a Release
  build). Manifest tests take a data dir argument (CMake passes
  `build/manifest-test-data`); `SignatureScan`, `AcfPolicy` and
  `AppOverviewPolicy` take none and can be run directly.
- CI runs exactly the configure/build Debug/ctest/node commands above, in order.
- `AppOverviewPolicy` is the pure policy suite for SteamUI ownership rules;
  update it when changing `source/hooks/ui/AppOverviewPolicy.h`.

## Layout and wiring

- `source/core/entry.cpp` = exported bootstrap; `source/core/Orchestrator.cpp`
  holds the ordered `kInstallOrder` / `kUninstallOrder` hook lists.
- Hook modules live in `source/hooks/{client,ui,capture}`; runtime services in
  `source/runtime`; Lua bindings in `source/config/LuaBindings.cpp`; scanning in
  `source/patterns`.
- New `.cpp` files must be added to `source/CMakeLists.txt`. New hook modules
  in Orchestrator need entries in **both** install and uninstall lists; hooks
  installed inside `PackagePatch`/`SteamCapture`/`SteamUI` use their own
  `LM_INSTALL`/`LM_REMOVE` transactions.
- `source/proto/steam_messages.proto` is compiled twice by protoc: full
  `libprotobuf` for Debug, `libprotobuf-lite` for Release.
- `source/runtime/ManifestRetry.js` is embedded at configure time via
  `configure_file`; edit the JS, not a generated header.
- Version comes from `-DLUMACORE_VERSION`, else `git describe`, else `dev`;
  surfaced as `lumacore_version` in `status.json`.

## Startup, threading, and SteamUI invariants

- Bootstrap ordering in `entry.cpp` is load-bearing: set Steam paths →
  `Settings::Load` → `OnlineFixInject::InstallSpawnHooks` +
  `StartWebHelperInjector` → `Logger::InitModules` → parse `stplug-in` Lua and
  call `SteamCapture::MarkLuaLoaded()` → `PrepareAndLoad`/pattern fetch/hooks.
  Spawn hooks must be armed before slow work or steamwebhelper misses the CEF
  flag/payload; Lua must be parsed before package hooks so
  `GetSubscribedApps`/startup package injection see all roots.
- All package-0 vector mutations and license refresh calls
  (`MarkLicenseAsChanged`, `ProcessPendingLicenseUpdates`) must run on
  steamclient's main thread. `DirWatch` and startup retry only queue via
  `SteamCapture::RequestLicenseRefresh` / `TryStartupPackageInjection`; drains
  run at the tails of hooked steamclient functions (`MarkLicenseAsChanged`,
  `ProcessPendingLicenseUpdates`, `GetPackageInfo`, `LoadPackage`,
  `CheckAppOwnership`, `IPCProcessMessage`). Never call
  `NotifyLicenseChanged()` directly from a non-main thread.
- Startup package injection is gated until `MarkLuaLoaded()`; partial Lua sets
  injected from an early hook cause missing library cards.
- SteamUI `CSteamApp::OwnershipFlags` writes are single-bit and gated by
  `AppOverviewPolicy` (`InspectAppOverview` + probe latch); never overwrite the
  whole dword. `OwnershipAction::Clear` is only for explicitly removed,
  non-Steam-provided Lua apps. `CSteamUIAppControllerRunFrame` must forward to
  the original first, then drain removal/touch/restore queues.
- Remote DLL injection (`OnlineFixInject::InjectPayload`,
  `LumaCorePayload/RemoteDllDeploy.h`): if `WaitForSingleObject` on the remote
  `LoadLibraryW` thread times out, do **not** free the remote path buffer — the
  blocked thread still reads it and crashes in `wcslen`. Leak the tiny buffer.
- "Remove this game" delivery: `RemoveGame` writes `steamui\luma-removegame.js`;
  the live UI gets it from `LumaCorePayload`'s `WebHelperHtmlRedirect` or the
  CEF DevTools channel (`[dev] cef_debug_port`, spawn hook appends
  `--remote-debugging-port`). If the menu item is missing, check that
  `steamwebhelper` has the current payload module loaded and either the
  DevTools port is listening or the payload redirect installed. Stale DLLs in
  the Steam root are a common cause: copy all four DLLs together
  (`LumaCorePayload.dll` carries `LUMACORE_PAYLOAD_VER`, checked by the host).

## Pattern + hook rules

- Hook addresses resolve through the per-build TOML pattern map
  (`ByteSearch(module, "Name")` / `PatternFetcher`). There are no compiled-in
  byte arrays; a few resolvers use `StringXRefSig` lookup-key arrays.
- TOML files are keyed by lowercase SHA-256 of the target DLL, then by
  FNV-1a-32 of the function name, with `name`, `rva`, `sig` (`?`/`??`
  wildcards). Cache lives in `<Steam>/lumacore/pattern/luatools/`.
- Signature bytes are verified at `base + rva` before a detour attaches. A miss
  is recorded in `status.json`; the hook is skipped, not fatal.
- Adding a hook name requires the LuaTools/MigoReleases feeds to publish it, or
  it will never resolve on real Steam builds.

## Config, logs, runtime

- `lumacore.toml` sits next to `steam.exe`; `lumacore.toml.example` is the full
  documented option set. `[dev] cef_debug_port` enables CEF DevTools on
  `127.0.0.1:<port>` (also lets `json/list` inspect the live UI targets).
- Lua configs are `.lua` files in `Steam\config\stplug-in\`, hot-reloaded by
  `DirWatch`: `addappid`, `addtoken`, `setManifestid`, `setAppticket`,
  `setEticket`, `seteticketurl`, `forcedenuvo`, `addprocess`, `pinInstalled`, ...
- Logging (`LOG_*` macros) is compiled in only for Debug
  (`LUMACORE_LOGGING_ENABLED`); Release compiles them to no-ops. Per-module
  logs, `status.json`, and the pattern cache live in `<Steam>/lumacore/`.
- `status.json` is the quick live diagnostic: `lumacore_build_stamp`,
  `hooks_installed`/`hooks_missed`, `startup_safe`, `steamui_attach_state`,
  `lua_files_loaded`, `getsubscribed_roots`, `package0_*`,
  `last_hot_reload_*`, `last_ui_*_queued`.
- To test a build against live Steam, close Steam fully (wait for `steam.exe`
  and `steamwebhelper` to exit), copy the four `build/Release/*.dll` files into
  the Steam root, then start `steam.exe`. Replacing DLLs while Steam is running
  fails or leaves mixed versions.

## Release

- CI (`.github/workflows/release.yml`) runs on every push to `main`, computes
  the next `V<n>` tag from the release list, builds Release+Debug, runs tests,
  verifies all four DLLs, and publishes ZIPs.
- Never hardcode or reuse a tag; it must stay above upstream
  `KoriaPolis/LumaCore` (currently V36) or installs will "update" downward.
- A failed `gh release list` must fail the job, never fall back to a guessed tag.

## Reference docs

`docs/LumaCore.md` (subsystem + Lua/TOML reference), `docs/Manifest*.md`
(manifest acquisition, auto-updater, hook evidence). Treat these as prose; the
CMake files and `lumacore.toml.example` are authoritative for commands/options.
