// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#pragma once

#include <cstdint>
#include <string>

#include "Steam/Types.h"

// "Remove this game" — full removal of a Lua-added game from files AND from
// the live library view, going beyond Steam's native Uninstall (which keeps
// the library entry).
//
// Division of labour:
//   * JS menu item (steamui/luma-removegame.js, injected into index.html)
//     appends "Remove this game" to the library context menu — Lua-added apps
//     only, gated on the appid list published in steamui/luma-apps.js. A click
//     opens a confirmation dialog; on confirm the page fetches
//     /luma-purge-<appid>.js.
//   * The webhelper payload's CreateFileW hook sees that read and queues a
//     marker file under lumacore\purge\ (the page itself has no filesystem
//     access, and the JS console dispatches inside webhelper's steamclient,
//     so no Steam API is involved in the trigger).
//   * RemoveGame::HandleRunFrame (called from SteamUI's CSteamUIAppController
//     RunFrame hook) drains those markers and purges the app: the per-app
//     registry key, the depotcache manifest entries for the app's depots,
//     the shadercache directory, and the stplug-in .lua file itself.
//   * Dropping the .lua file reuses the existing DirWatch -> UnloadFile ->
//     RequestLicenseRefresh -> QueueLibraryRemoval chain, which runs the
//     license refresh on steamclient's main thread and evicts the card from
//     the live library.
//
// HandleRunFrame additionally watches the k_EAppStateUninstalled transition
// for Lua-tracked apps, so games that were really installed and then
// uninstalled through Steam's own flow get their leftovers purged too.
//
// Scope is deliberately Lua-added games only: owned/Steam-provided games
// resurface on the next license refresh and would fight the client.
namespace RemoveGame {

    // Publishes the UI assets the menu needs: steamui\luma-removegame.js (the
    // menu script, with the tracked appids baked in) and steamui\luma-apps.js
    // (the live appid list it gates on). Re-written at every startup.
    //
    // Deliberately does NOT touch steamui\index.html: Steam verifies the sizes
    // of its own files on every start and re-downloads the client package when
    // one differs, so patching it turned every launch into a client update.
    // Delivery into the live UI happens over CEF DevTools instead
    // ([dev] cef_debug_port). Safe to call from any thread.
    void PublishUiAssets();

    // Watch hook for SteamUI's RunFrame. Reads AppStateFlags per Lua-tracked
    // library app through SteamUI::GetAppStateFlags; on a transition into
    // k_EAppStateUninstalled it purges the app and drops its .lua so the
    // existing removal chain evicts the card. Also drains the lumacore\purge
    // markers queued by the menu script's confirmed clicks. Called on Steam's
    // UI thread.
    void HandleRunFrame(void* pController);

    // Startup: delete the .lua files whose removal was deferred (see
    // PurgeApp) and clear the pending list. MUST run before the Lua folder
    // is scanned — ParseDirectory calls it first — so a removed app never
    // loads and never reaches the library. Idempotent.
    void ApplyPendingLuaDeletions();

    // Hot-reload re-add: drop fullPath from the pending-deletion list so a
    // .lua the user put back is not deleted at the next startup.
    void CancelPendingLuaDeletion(const std::string& fullPath);

    // Removes every LumaCore-managed artefact for a Lua-added app — the
    // per-app registry key, the depotcache manifests named in the .lua, the
    // shadercache directory — and deletes the .lua file live. If the live
    // delete fails, its path falls back to deletion at the next startup
    // (ApplyPendingLuaDeletions). Safe for never-installed apps: without an
    // appmanifest Steam owns no real files, so only LumaCore's own artefacts
    // are touched and real game data (C:\Program Files (x86)\Steam\steamapps\
    // common\<installdir>) is never deleted here. Called on Steam's UI thread
    // from HandleRunFrame.
    void PurgeApp(AppId_t appId);

    // Clears watcher state on unhook. Does NOT un-inject the menu script;
    // Steam updates rewrite index.html on their own.
    void Reset();

}  // namespace RemoveGame