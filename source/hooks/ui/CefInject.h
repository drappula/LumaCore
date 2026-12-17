// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#pragma once

#include <string>

// Delivers the library-menu script into the running Steam UI over CEF's
// DevTools protocol ([dev] cef_debug_port).
//
// Why this exists: the game context menu is rendered in-page inside the Steam
// UI document, which carries no <script> tag of ours, and patching
// steamui\index.html is off the table (Steam verifies the sizes of its own
// files at every start and re-downloads the client package when one differs).
// The DevTools channel is the only runtime way in.
namespace CefInject {

    // One attempt: lists the page targets on 127.0.0.1:port and, for each,
    // evaluates the script now (Runtime.evaluate) and — when registerForNewDocs
    // is set — registers it for future documents
    // (Page.addScriptToEvaluateOnNewDocument). The script self-guards on
    // window.__lumaRemoveGame, so repeat calls and documents without a library
    // are no-ops. Returns true when at least one target accepted the frames.
    // Safe to call from any thread.
    bool PushScript(const std::string& script, int port, bool registerForNewDocs = true);

    // Retries PushScript in the background: warm-up attempts cover the first
    // ~80s (the UI and its target list only exist a few seconds after
    // LumaCore's bootstrap), then a cheap re-push every 30s for the rest of
    // the session, so UI documents recreated later are healed too.
    void PushScriptAsync(std::string script, int port);

}  // namespace CefInject
