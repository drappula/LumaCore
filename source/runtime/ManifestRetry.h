// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#pragma once
#include "ManifestTypes.h"
namespace ManifestRetry {
    void Prepare(const std::filesystem::path& root);
    void Published(const ManifestUpdate::Request& request);
    void Observed(const ManifestUpdate::Request& request, int32_t originalResult);
    void Tick(const std::filesystem::path& root, bool enabled, int existingDebugPort);
    void Stop(const std::filesystem::path& root);
}
