// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#pragma once
#include "ManifestTypes.h"
#include "ManifestProviders.h"
#include <optional>

namespace ManifestFetch {
    using ManifestUpdate::Request;
    using ManifestUpdate::Result;
    using ManifestUpdate::Deadline;
    // Workers never call Steam or Lua. EnsureAvailable only queues/joins and
    // waits; it never scans a directory or performs a network request.
    class Acquisition {
    public:
        explicit Acquisition(std::shared_ptr<const ManifestUpdate::Config>, ManifestProviders::Transport = {});
        ~Acquisition();
        Result EnsureAvailable(const Request&, Deadline callerDeadline, bool demand = true);
        void Configure(std::shared_ptr<const ManifestUpdate::Config>);
        void Retry(uint32_t depotId, uint64_t gid);
        std::vector<std::pair<Request, int32_t>> DrainHookResults();
        void Stop();
    private:
        struct Impl;
        std::unique_ptr<Impl> impl;
    };
    void Start(const std::filesystem::path& activeSteamRoot);
    void Stop();
    Result EnsureAvailable(const Request&, Deadline callerDeadline);
    void Enqueue(const Request&);
    void ClearCache();
    void RecordHookResult(const Request&, Result, int32_t original, uint64_t waitUs, uint64_t originalUs);
    void SetHookCoverage(bool attached);

    // Explicit request-code compatibility. Manifest files never produce codes.
    void Submit(uint64_t jobId, uint64_t gid, uint32_t appId, uint32_t depotId);
    std::optional<uint64_t> Resolve(uint64_t jobId);
    void Discard(uint64_t jobId);
}
