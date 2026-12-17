// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace ManifestUpdate {
    using Clock = std::chrono::steady_clock;
    using Deadline = Clock::time_point;
    struct Request {
        uint32_t appId = 0;
        uint32_t depotId = 0;
        uint64_t gid = 0;
        std::string branch;
        bool branchVerified = false;
    };
    struct Config {
        uint64_t revision = 0;
        bool enabled = false;
        std::vector<std::string> sources{"free", "hubcap", "ryuu"};
        std::filesystem::path steamRoot;
        std::filesystem::path credentialsFile = L"lumacore/provider_credentials.dat";
        std::vector<std::filesystem::path> localSources;
        std::string archiveUrl = "https://manifest.luastools.xyz/m/{depotid}/{gid}";
        // Free Sources: one credential-free source (source name "free") that
        // walks the archive and the request-code mirrors in order — luatools,
        // manifestdex, steamrun, wudrm — and stops at the first manifest whose
        // depot/GID verifies. It is the only free source SteaMidra offers.
        //
        // The code mirrors only hand out a 64-bit manifest request code, so the
        // manifest itself comes from the Steam content server named by the
        // directory service. {host} and {code} are expanded there; the three
        // shared tokens are also accepted.
        std::string wudrmUrl = "https://gmrc.wudrm.com/manifest/{gid}";
        std::string manifestdexUrl = "https://manifest.manifestdex.com/{gid}";
        std::string steamrunUrl = "https://manifest.steam.run/api/manifest/{gid}";
        // Each mirror gates on a User-Agent. ManifestDeX answers only to its
        // own client string; anything else (including a browser or Valve UA)
        // gets the Cloudflare interstitial. These are the values ASSella ships.
        std::string wudrmUserAgent = "curl/7.88.1";
        std::string manifestdexUserAgent = "ManifestDeX/1.0";
        std::string steamrunUserAgent = "Valve/Steam HTTP Client 1.0";
        std::string cdnDirectoryUrl =
            "https://api.steampowered.com/IContentServerDirectoryService/GetServersForSteamPipe/v1/?cell_id=0";
        std::string cdnManifestUrl = "https://{host}/depot/{depotid}/manifest/{gid}/5/{code}";
        int freeCodeTimeoutSec = 6;
        std::string ryuuCredentialType = "premium";
        int preseedWaitMs = 5000;
        int requestDeadlineSec = 60;
        int providerTimeoutSec = 15;
        int negativeTtlSec = 600;
        size_t maxManifestBytes = 64u * 1024u * 1024u;
        size_t maxBundleBytes = 128u * 1024u * 1024u;
        bool emptyDepotGuard = false;
        bool backupEnabled = false;
        bool restoreOnStart = false;
        bool retryDebugDelivery = false;
        std::vector<std::string> codeUrls;
        int codeTimeoutSec = 12;
    };
    enum class State { Ready, Pending, Unavailable };
    enum class Reason {
        None, Disabled, InvalidRequest, Saturated, Stopped, Missing,
        InvalidContent, Network, Deadline, CredentialsMissing, CredentialsInvalid,
        Quota, Capability, BranchUnknown, Filesystem, Busy
    };
    struct Result {
        State state = State::Unavailable;
        Reason reason = Reason::None;
        // Reserved with the shared job. Hook completion publishes one atomic
        // app/result pair; recovery never depends on best-effort logging.
        std::shared_ptr<std::atomic<uint64_t>> hookOutcome;
    };
    const char* Name(Reason reason);
}
