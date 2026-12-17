// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#pragma once
#include <cstdint>
#include <string_view>

namespace ManifestIdentity {
    struct Identity { uint32_t depotId = 0; uint64_t gid = 0; };
    bool Inspect(std::string_view bytes, Identity& out, size_t limit = 67108864);
    bool Matches(std::string_view bytes, uint32_t depotId, uint64_t gid,
                 size_t limit = 67108864);
}
