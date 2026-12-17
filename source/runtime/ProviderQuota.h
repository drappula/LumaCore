// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#pragma once
#include "ManifestTypes.h"
#include <optional>

namespace ProviderQuota {
    struct Decision { bool allowed = false; int64_t retryEpoch = 0; uint64_t sequence = 0; };
    Decision Reserve(const std::filesystem::path& root, const std::string& account,
                     const std::string& bucket, ManifestUpdate::Deadline deadline,
                     const std::shared_ptr<std::atomic_bool>& cancel = {});
    // Allocate a persistent ordering token immediately before a usage probe.
    uint64_t Sequence(const std::filesystem::path& root, const std::string& account,
                      const std::string& bucket, ManifestUpdate::Deadline deadline,
                      const std::shared_ptr<std::atomic_bool>& cancel = {});
    bool Observe(const std::filesystem::path& root, const std::string& account,
                 const std::string& bucket, int64_t remaining, int64_t resetEpoch,
                 uint64_t beforeProbe, ManifestUpdate::Deadline deadline,
                 const std::shared_ptr<std::atomic_bool>& cancel = {});
    void RefundUnsent(const std::filesystem::path& root, const std::string& account,
                      const std::string& bucket, uint64_t reservation, ManifestUpdate::Deadline deadline,
                      const std::shared_ptr<std::atomic_bool>& cancel = {});
    void Complete(const std::filesystem::path& root, const std::string& account,
                  const std::string& bucket, uint64_t reservation, ManifestUpdate::Deadline deadline,
                  const std::shared_ptr<std::atomic_bool>& cancel = {});
}
