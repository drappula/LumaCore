// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#pragma once
#include "ManifestTypes.h"
#include "config/LuaLoader.h"
#include <span>

namespace ManifestContext {
    struct Depot { uint32_t id, parent, dlc; };
    void Observe(uint32_t app, std::span<const Depot> primary, std::span<const Depot> shared);
    bool Eligible(const LuaLoader::ManifestPolicy&, const ManifestUpdate::Request&);
    bool RejectEmptyPrimary(uint32_t app, bool enabled, bool managed, bool primaryEmpty);
}
