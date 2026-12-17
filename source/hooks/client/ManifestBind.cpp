// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#include "hooks/client/ManifestBind.h"
#include "hooks/Macros.h"
#include "core/entry.h"
#include "runtime/ManifestContext.h"
#include "patterns/PatternFetcher.h"
#include <format>
#include <mutex>
#include <string>
#include <intrin.h>

// hook that patches depot gid/size in the output vector after Steam builds it.
// we don't hook BIsDlcEnabled / IsAppDlcInstalled / IsCloudEnabledForApp —
// CheckAppOwnership already covers those, adding em would be redundant.

namespace ManifestBind::Internal {
    bool g_guardBuildSupported = false;

    constexpr uint32_t kDepotHardCap = 8192;

    // safe window over CUtlVector<DepotEntry> — Steam's internal layout
    class DepotBank {
        CUtlVector<DepotEntry>* m_store = nullptr;
        uint32_t m_items = 0;

    public:
        explicit DepotBank(CUtlVector<DepotEntry>* store) : m_store(store) {
            if (!m_store || !m_store->m_Size) return;
            m_items = m_store->m_Size;
            if (m_items > kDepotHardCap) {
                LOG_MANBND_WARN("BuildDepotDependency: clipping count {} to {}", m_items, kDepotHardCap);
                m_items = kDepotHardCap;
            }
            if (!m_store->m_Memory.m_pMemory) {
                LOG_MANBND_ERROR("BuildDepotDependency: backing memory is null");
                m_items = 0;
            }
        }

        bool HasEntries() const { return m_items > 0; }
        uint32_t Len() const { return m_items; }
        const DepotEntry& Get(uint32_t ix) const { return m_store->m_Memory.m_pMemory[ix]; }
        DepotEntry& Mut(uint32_t ix) { return m_store->m_Memory.m_pMemory[ix]; }

        std::string DumpEntry(uint32_t ix) const {
            const auto& e = Get(ix);
            return std::format("[DepotId={} | AppId={} | Gid={} | Size={} | Dlc={} | Lcs={} | Carry={} | Shared={}]",
                e.DepotId, e.AppId, e.ManifestGid, e.ManifestSize, e.DlcAppId,
                (int)e.LcsRequired, (int)e.bNotNewTarget, (int)e.SharedInstall);
        }
    };

    // walk the depot list and slap in any overrides from lua config
    static void SlapManifestOverrides(DepotBank& bank, AppId_t app, const LuaLoader::ManifestPolicy& policy) {
        if (!bank.HasEntries()) return;
        const auto& overrides = policy.pins;
        if (overrides.empty()) return;

        static std::once_flag s_once;
        std::call_once(s_once, [&]() {
            LOG_MANBND_INFO("manifest-map-dump size={}", static_cast<uint32_t>(overrides.size()));
            for (const auto& [k, v] : overrides)
                LOG_MANBND_INFO("manifest-map-entry depot={} gid={}", k, v.gid);
        });

        uint32_t idx = 0;
        while (idx < bank.Len()) {
            uint64_t key = static_cast<uint64_t>(bank.Get(idx).DepotId);
            auto it = overrides.find(key);
            const auto& depot = bank.Get(idx);
            if (it != overrides.end() && policy.Eligible(app, depot.DepotId, depot.AppId)
                && (!depot.DlcAppId || !policy.steamProvided.contains(depot.DlcAppId))) {
                uint64_t newSz = it->second.size ? it->second.size : bank.Get(idx).ManifestSize;
                LOG_MANBND_INFO("manifest-override depot={} gid={}->{} size={}->{}",
                    bank.Get(idx).DepotId, bank.Get(idx).ManifestGid, it->second.gid,
                    bank.Get(idx).ManifestSize, newSz);
                bank.Mut(idx).ManifestGid  = it->second.gid;
                bank.Mut(idx).ManifestSize = newSz;
            } else {
                LOG_MANBND_INFO("manifest-scan depot={} gid={} appid={} size={} mapSize={}",
                    bank.Get(idx).DepotId, bank.Get(idx).ManifestGid,
                    bank.Get(idx).AppId, bank.Get(idx).ManifestSize,
                    static_cast<uint32_t>(overrides.size()));
            }
            ++idx;
        }
    }

} // namespace ManifestBind::Internal

namespace {
    using ManifestBind::Internal::DepotBank;
    using ManifestBind::Internal::SlapManifestOverrides;

    LM_HOOK(BuildDepotDependency, bool, void* pUserAppMgr, AppId_t AppId,
              void* pUserConfig, CUtlVector<DepotEntry>* pDepotInfo,
              CUtlVector<DepotEntry>* pSharedDepotInfo, void* pSteamApp,
              uint32_t* pBuildId, bool* pbBetaFallback)
    {
        bool ok = oBuildDepotDependency(pUserAppMgr, AppId, pUserConfig,
            pDepotInfo, pSharedDepotInfo, pSteamApp, pBuildId, pbBetaFallback);

        if (!ok) return false;
        DepotBank db(pDepotInfo), shared(pSharedDepotInfo);
        auto policy = LuaLoader::GetManifestPolicy();
        bool managed = policy->trackedApps.contains(AppId) && !policy->steamProvided.contains(AppId);
        const auto callerRva = reinterpret_cast<uintptr_t>(_ReturnAddress()) - reinterpret_cast<uintptr_t>(diversion_hModule);
        // Only the verified config-refresh caller handles false without
        // pausing a content update as InvalidContentConfiguration.
        const bool refreshCaller = ManifestBind::Internal::g_guardBuildSupported && callerRva == 0x517ebf;
        if (ManifestContext::RejectEmptyPrimary(AppId, refreshCaller && Settings::ManifestConfig()->emptyDepotGuard,
                                               managed, !db.HasEntries())) {
            LOG_MANBND_WARN("BuildDepotDependency app={} transient empty primary list", AppId);
            return false;
        }
        std::vector<ManifestContext::Depot> primaryIds, sharedIds;
        for (uint32_t i = 0; i < db.Len(); ++i) {
            const auto& d = db.Get(i); primaryIds.push_back({d.DepotId, d.AppId, d.DlcAppId});
        }
        for (uint32_t i = 0; i < shared.Len(); ++i) {
            const auto& d = shared.Get(i); sharedIds.push_back({d.DepotId, d.AppId, d.DlcAppId});
        }
        ManifestContext::Observe(AppId, primaryIds, sharedIds);
        SlapManifestOverrides(db, AppId, *policy);
        SlapManifestOverrides(shared, AppId, *policy);
        return ok;
    }

} // anonymous namespace

namespace ManifestBind {

    void Install() {
        Internal::g_guardBuildSupported = PatternFetcher::Get(diversion_hModule).sha ==
            "253e0a11a4415b38c78a42f7bdd6ecc426455f06c1ba6453a48090df3142dbbc";
        LM_TX_BEGIN();
        LM_INSTALL(BuildDepotDependency);
        LM_TX_COMMIT();
    }

    void Uninstall() {
        LM_TX_BEGIN();
        LM_REMOVE(BuildDepotDependency);
        LM_TX_COMMIT();
    }
}
