// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#pragma once

#include <string>
#include <vector>
#include <windows.h>
#include "runtime/ManifestTypes.h"

namespace Settings {

    enum class LogLevel { Trace, Debug, Info, Warn, Error };

    void Load(const std::string& configPath);
    struct ReloadResult { bool reloaded = false; bool luaPathsChanged = false; };
    ReloadResult ReloadIfChanged();
    std::shared_ptr<const ManifestUpdate::Config> ManifestConfig();

    // [log]
    inline LogLevel logLevel = LogLevel::Debug;

    // When true, every per-module logger is forced to Trace at startup so
    // we get the most detailed possible log of every IPC, network packet,
    // and hook call. Useful for diagnosing launch failures (Steam error 54
    // and similar). Defaults on so users do not need to touch config.toml
    // before sending logs.
    inline bool verbose = true;

    // derived from configPath: <steam>/lumacore/
    inline std::string logDir;

    // [lua]
    inline std::vector<std::string> luaPaths;

    // [lua] http_allowlist
    // Extra hosts that lcHttpGet() lua binding may reach. The default set
    // (manifesthub, github raw, jsdelivr cdn) is hardcoded and always
    // honoured even when the user clears this list. Any host in this
    // list is matched case-insensitively against the URL's host portion;
    // exact match only, no wildcards. Anything not on the combined list
    // gets a 403/empty-body response without the network ever being hit,
    // which is the data-exfil mitigation. Adding "*" is treated as
    // empty (we do NOT support disabling the gate).
    inline std::vector<std::string> luaHttpAllowlistExtra;

    // [pattern_fetch] mirror
    // Optional URL template for the pattern repo, with {subdir} and {sha}
    // placeholders. On a cache miss, the mirror precedes the built-in
    // LuaTools -> GitHub -> jsDelivr chain.
    inline std::string patternMirror;

    // [pattern_fetch] require_signed
    // When true, the pattern fetcher refuses every TOML body whose .sig
    // sidecar fails RSA-PSS-SHA256 verification against the LumaCore-
    // embedded public key. The signature lives at <body_url>.sig — same
    // path with a ".sig" suffix appended. When false, we still verify and
    // log a warning on a missing/bad signature but installed entries from
    // unsigned legs are accepted for back-compat with pattern repos that
    // haven't started shipping signatures yet. Default false until the
    // pattern repo rolls out signed TOMLs across the whole tree, then
    // flip this to true to make rejection fatal.
    inline bool patternRequireSigned = false;

    // [manifest_fetch]
    // URL templates the wire-level GetManifestRequestCode bridge hits when
    // Steam asks for a manifest gid we have a depot binding for but the
    // server returned eresult != OK. Placeholders: {gid}, {appid}, {depotid}.
    // The body is parsed as either a plain decimal uint64 OR a JSON object
    // with a "content" digit-string field, so wudrm-style and steam.run-style
    // endpoints both work as is.
    //
    // The list is tried in order, first one that gives back a parseable code
    // wins. An empty list (e.g. user set [manifest_fetch] urls = []) disables
    // the bridge and lets the original eresult fall through.
    //
    // Single-string [manifest_fetch] url = "..." is honoured for back-compat
    // by Settings::Load: when present it OVERRIDES the chain (single-URL mode).
    // [manifest_fetch] urls = [...] takes precedence over the single form.
    inline std::vector<std::string> manifestFetchUrls;

    // Total deadline for explicitly configured request-code compatibility.
    inline int manifestFetchTimeoutSec = 12;
    inline std::vector<std::string> manifestFetchTrustedHosts;

    // [manifest_fetch] archive_*
    //
    // Migration inputs only when manifest_update is absent. Runtime code
    // consumes ManifestConfig() instead of these mutable parsing fields.
    inline bool manifestFetchArchiveEnabled = true;
    inline std::string manifestFetchArchiveUrl =
        "https://manifest.luastools.xyz/m/{depotid}/{gid}";
    // Empty = auto-resolve: HKCU\Software\Valve\Steam SteamPath, falling
    // back to <steam root next to LumaCore.dll>\depotcache.
    inline std::string manifestFetchArchiveDir;

    inline bool statsEnableApi = true;
    inline bool processExtensionEnabled = false;
    inline std::string processExtensionX86;
    inline std::string processExtensionX64;

    // [onlinefix]
    // Master switch for the CreateProcessW/AsUserW injection hooks that load
    // LumaCorePayload.dll into -onlinefix game processes. Set to false when
    // only Lua-level decoy / ticket forging is needed (no multiplayer bridge).
    inline bool onlineFixInjectEnabled = true;

    // Whether a masked (480) session tells friends the real game name instead
    // of showing as "Spacewar". Presence only — the wire identity stays 480
    // either way. false leaves the masked session anonymous on the friends
    // list, which is what you want for private testing.
    inline bool onlineFixShowPresence = true;

    // Per-app policy, empty = no opinion. Exact appids.
    //   mask_apps     run this app masked even without the -onlinefix flag
    //   presence_apps limit the name override to these apps (empty = every app)
    //   exclude_apps  never mask this app; beats mask_apps and -onlinefix,
    //                 because the game asked to stay on its real identity
    inline std::vector<uint32_t> onlineFixMaskApps;
    inline std::vector<uint32_t> onlineFixPresenceApps;
    inline std::vector<uint32_t> onlineFixExcludeApps;

    // [steamstub]
    // When true, SteamStubAuto automatically activates the Spacewar route
    // for Lua-tracked games that have SteamStub protection and aren't
    // owned. Set to false to disable automatic bypass (manual stub flag
    // override in the Lua pattern still works).
    inline bool steamstubAutoEnabled = false;

    // [dev]
    // CEF DevTools port. Non-zero makes LumaCore append
    // --remote-debugging-port=127.0.0.1:<port> to the steamwebhelper BROWSER
    // process (the only one spawned without a --type= switch). That exposes
    // the Chrome DevTools Protocol for the Steam UI, which is what lets the
    // library menu script be injected at runtime — and re-injected on every
    // document load — instead of patching steamui\index.html, a file Steam's
    // startup file verification keeps restoring. It doubles as a live DOM
    // debugger (devtools at 127.0.0.1:<port>).
    // Security: any local process that can reach the port can drive the UI's
    // SteamClient surface, so leave this at 0 unless actively debugging.
    inline int cefDebugPort = 0;

    // [boot]
    // When true, BootDiag::ReportMissing shows a MessageBoxA popup with
    // Steam build ID and steamclient SHA256 when IPC specs cannot be
    // loaded (pattern repo doesn't yet support this build). Default false
    // so users are not surprised by a popup on first launch. When a Steam
    // update breaks dispatch, users can flip this to true and share the
    // popup content in bug reports.
    inline bool diagnosticPopupEnabled = true;


}

