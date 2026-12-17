// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#pragma once
#include "ManifestTypes.h"
#include <string_view>

namespace DepotCachePublisher {
    std::filesystem::path Destination(const ManifestUpdate::Config&, const ManifestUpdate::Request&);
    bool Read(const std::filesystem::path&, size_t limit, std::string& bytes);
    bool AtomicWrite(const std::filesystem::path&, std::string_view bytes);
    bool Publish(const ManifestUpdate::Config&, const ManifestUpdate::Request&, std::string_view bytes);
    bool FindLocal(const ManifestUpdate::Config&, const ManifestUpdate::Request&);
    void Restore(const ManifestUpdate::Config&, const std::atomic_bool& stop);
    void CleanStaging(const std::filesystem::path&);
}
