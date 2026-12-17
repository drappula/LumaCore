// LumaCore — Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#pragma once

#include <cstdint>
#include <cstddef>
#include "core/entry.h"

// Hooks targeting steamui.dll:
//   * LoadModuleWithPath  -> observes steamclient64.dll loads and records
//                            whether SteamUI ended up on the same HMODULE
//                            LumaCore hooked. It never substitutes a module:
//                            LumaCore hooks Steam's own root DLL directly.
//   * RemoveAppOverview   -> evict a card from the live library UI by
//                           emitting a synthesized CAppOverview_Change to
//                           every registered webhelper subscriber.
namespace SteamUI {
    void CoreHook();
    void CoreUnhook();

    // Reads CSteamApp::AppStateFlags for appId through the resolved
    // GetAppByID primitive. Returns k_EAppStateInvalid when the app or
    // the primitive is unavailable, so callers can distinguish "missing"
    // from a genuine k_EAppStateUninstalled transition.
    std::uint32_t GetAppStateFlags(void* pController, AppId_t appId);

    // Drop appId from the webhelper's m_mapApps and clear the host-side
    // CSteamApp owned flag so the next full snapshot also excludes it.
    void RemoveAppOverview(AppId_t appId);

    // Queues an appId for removal from the library UI on the next
    // CSteamUIAppControllerRunFrame tick. Thread-safe.
    void QueueLibraryRemoval(AppId_t appId);

    // Queues a safe MarkAppChange touch for newly added roots on the next
    // CSteamUIAppControllerRunFrame tick. Thread-safe.
    void QueueLibraryTouch(AppId_t appId);

    // Cancels a queued removal when the app is added again before
    // the UI drains it. Thread-safe.
    void CancelLibraryRemoval(AppId_t appId);

    // Marks an app as explicitly removed by "Remove this game" so the
    // SteamUI overview path clears only its cached Owned bit. Thread-safe.
    void MarkExplicitRemoval(AppId_t appId);

    // Clears an explicit-removal mark when removal could not be completed.
    void ClearExplicitRemoval(AppId_t appId);
}
