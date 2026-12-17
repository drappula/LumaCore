// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#pragma once
#include "ManifestTypes.h"
#include "ProviderCredentials.h"
#include "RuntimeHttp.h"
#include <functional>

namespace ManifestProviders {
    // Source names accepted from [manifest_update] sources, in order:
    //   free   "Free Sources": walks luatools -> manifestdex -> steamrun ->
    //          wudrm and stops at the first verified manifest. This is the only
    //          credential-free source SteaMidra offers.
    //   luatools / custom  raw manifest archive ({depotid}/{gid} template)
    //   manifestdex, steamrun, wudrm
    //          request-code mirror -> Valve CDN download (Free Sources legs)
    //   hubcap             authenticated single-manifest API
    //   ryuu               authenticated app bundle (ZIP)
    //   depotbox           metadata only, reports Reason::Capability
    struct Outcome {
        ManifestUpdate::Reason reason = ManifestUpdate::Reason::Missing;
        std::string bytes;
        std::string provider;
        bool attempted = false;
        int64_t retryEpoch = 0;
    };
    using Transport = std::function<RuntimeHttp::Response(std::string_view, const RuntimeHttp::Options&)>;
    class Router {
    public:
        explicit Router(Transport transport = {});
        ~Router();
        Outcome Fetch(const ManifestUpdate::Config&, const ManifestUpdate::Request&,
                      std::shared_ptr<const ProviderCredentials::Snapshot>,
                      ManifestUpdate::Deadline, const std::shared_ptr<std::atomic_bool>&);
        void Retry(uint32_t depotId, uint64_t gid);
    private:
        struct Impl;
        std::unique_ptr<Impl> impl;
    };
    bool ExtractExact(std::string_view zip, const ManifestUpdate::Request&,
                      size_t maxManifest, std::string& out);
}
