// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#pragma once

#include "core/entry.h"

#include <cstdint>
#include <string>

namespace OnlineFixInject {
    void Install();
    void Uninstall();

    // Installs just the CreateProcessW/AsUserW hooks, idempotently, without
    // touching payload state. Call this as early as possible in the bootstrap
    // worker thread: steam.exe spawns the steamwebhelper browser ~1s after
    // process start, well before the pattern fetch finishes, and a hook
    // installed later never sees that spawn — which is what appends CEF's
    // [dev] cef_debug_port flag.
    void InstallSpawnHooks();

    // Starts a background thread that injects LumaCorePayload.dll into every
    // steamwebhelper.exe child of this process for ~60s. Inside the helper the
    // payload redirects steamui\index.html reads to lumacore\index.patched.html,
    // which is how the UI gets the library-menu script without a Steam-owned
    // file being modified. Idempotent; safe to call early in bootstrap.
    void StartWebHelperInjector();

    void QueueInjection(const char* exePath, AppId_t realAppId);
    void RecordNoEos(uint32_t pid, const std::string& imageName, AppId_t realAppId);
    bool TryFallbackInject(uint32_t pid, const std::string& imageName, AppId_t realAppId);

    // True when an online-fix.me / SteamFix crack sits next to the executable.
    // Those files perform their own Spacewar spoof inside the game process, so
    // masking the same launch in the Steam client would give the session two
    // competing identities: the client reports 480, the game announces its real
    // appid, and lobby/invite routing breaks in a way that looks like a network
    // fault. The spawn hook bows out of both the manual -onlinefix route and the
    // SteamStub auto route when this returns true.
    //
    // Directories checked: the executable's own directory and the working
    // directory Steam passed. Case-insensitive (Win32 name lookup is).
    bool ForeignMaskPresent(const char* exePath, const char* workDir);
}
