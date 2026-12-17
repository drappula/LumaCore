// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "DepotManifestLoad.h"
#include "core/entry.h"
#include "hooks/Macros.h"
#include "patterns/PatternFetcher.h"
#include "runtime/ManifestContext.h"
#include "runtime/ManifestFetch.h"
#include <atomic>

namespace {
    std::atomic_bool g_enabled{false};
    bool CopyBranch(const char* context, char (&out)[129]) {
        if (!context) return false;
        __try {
            auto* text = reinterpret_cast<const unsigned char*>(context);
            for (size_t i = 0; i < sizeof(out); ++i) {
                auto c = text[i];
                if (!c) { out[i] = 0; return true; }
                if (i == sizeof(out) - 1 || c < 32 || c > 126) return false;
                out[i] = static_cast<char>(c);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        return false;
    }
    LM_HOOK(YldLoadDepotManifest, int32_t, void* manager, void* output,
            uint32_t app, uint32_t depot, uint64_t gid, const char* branchContext) {
        using namespace ManifestUpdate;
        const auto entered = Clock::now();
        Request request{app, depot, gid};
        Result acquired{State::Unavailable, Reason::Disabled};
        auto config = Settings::ManifestConfig();
        try {
          if (g_enabled && config->enabled) {
            char branch[129]{};
            if (CopyBranch(branchContext, branch)) {
                request.branch = branch[0] ? branch : "public";
                request.branchVerified = true;
            }
            auto policy = LuaLoader::GetManifestPolicy();
            if (ManifestContext::Eligible(*policy, request)) {
                acquired = ManifestFetch::EnsureAvailable(request,
                    entered + std::chrono::milliseconds(config->preseedWaitMs));
            }
          }
        } catch (...) { acquired = {State::Unavailable, Reason::Saturated}; }
        const auto beforeOriginal = Clock::now();
        const int32_t result = oYldLoadDepotManifest(manager, output, app, depot, gid, branchContext);
        const auto finished = Clock::now();
        try {
            if (config->enabled) ManifestFetch::RecordHookResult(request, acquired, result,
                std::chrono::duration_cast<std::chrono::microseconds>(beforeOriginal - entered).count(),
                std::chrono::duration_cast<std::chrono::microseconds>(finished - beforeOriginal).count());
        } catch (...) {}
        return result;
    }
}
void DepotManifestLoad::Install() {
    auto patterns = PatternFetcher::Get(diversion_hModule);
    // ABI evidence currently covers this build only. Other feeds can carry the
    // name without proving argument layout or caller lock context.
    if (patterns.sha != "253e0a11a4415b38c78a42f7bdd6ecc426455f06c1ba6453a48090df3142dbbc") {
        HookStatus::RecordMissed("YldLoadDepotManifest:unsupported-abi");
        ManifestFetch::SetHookCoverage(false); return;
    }
    PatternFetcher::RefreshIfMissing(diversion_hModule, "steamclient", "YldLoadDepotManifest");
    if (!PatternFetcher::Resolve(diversion_hModule, "YldLoadDepotManifest")) {
        HookStatus::RecordMissed("YldLoadDepotManifest:signature-mismatch");
        ManifestFetch::SetHookCoverage(false); return;
    }
    // Keep the common resolver, but check transaction completion before
    // publishing coverage. LM_INSTALL alone counts attempted attachment.
    if (DetourTransactionBegin() != NO_ERROR) { ManifestFetch::SetHookCoverage(false); return; }
    DetourUpdateThread(GetCurrentThread());
    LM_INSTALL(YldLoadDepotManifest);
    const auto error = DetourTransactionCommit();
    g_enabled = error == NO_ERROR && oYldLoadDepotManifest;
    if (!g_enabled) oYldLoadDepotManifest = nullptr;
    ManifestFetch::SetHookCoverage(g_enabled);
}
void DepotManifestLoad::Uninstall() {
    g_enabled = false;
    if (!oYldLoadDepotManifest) return;
    if (DetourTransactionBegin() != NO_ERROR) return;
    DetourUpdateThread(GetCurrentThread());
    DetourDetach(reinterpret_cast<PVOID*>(&oYldLoadDepotManifest), reinterpret_cast<PVOID>(hkYldLoadDepotManifest));
    DetourTransactionCommit();
    ManifestFetch::SetHookCoverage(false);
}
