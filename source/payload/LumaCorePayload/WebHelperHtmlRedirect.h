// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#pragma once

#include <windows.h>

// Runs inside steamwebhelper.exe.
//
// Steam verifies the sizes of its own files at every start
// ("BVerifyInstalledFiles: steamui\index.html is N bytes, expected M") and
// re-downloads the whole client package when one differs, so the UI document
// cannot be patched on disk. Instead, reads of <Steam>\steamui\index.html are
// redirected to <Steam>\lumacore\index.patched.html, a copy with our script tag
// appended that lives outside Steam's verified set.
//
// File-API interception is used rather than a CEF resource-handler hook: it is
// version-proof (no CEF ABI knowledge) and survives client updates.
namespace WebHelperHtml {

    // Installs the CreateFileW/A/2 redirect. `self` is this payload module,
    // whose path is used to locate the Steam root.
    void Install(HMODULE self);

}  // namespace WebHelperHtml
