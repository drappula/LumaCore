// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#pragma once
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace ProviderCredentials {
    enum class Status { Ready, Missing, Undecryptable, Malformed };
    struct Snapshot {
        Status status = Status::Missing;
        std::string hubcap, ryuuPremium, ryuuReseller, depotbox;
        std::string revision;
        ~Snapshot();
    };
    std::shared_ptr<const Snapshot> Load(const std::filesystem::path& path);
    std::string AccountId(std::string_view provider, std::string_view secret);
}
