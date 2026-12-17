// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "runtime/ManifestRetry.h"
#include "runtime/DepotCachePublisher.h"
#include "runtime/HookStatus.h"
#include "config/LuaLoader.h"
#include <iostream>
#include <nlohmann/json.hpp>
#include <windows.h>

namespace {
    bool recovered = false;
    std::shared_ptr<LuaLoader::ManifestPolicy> policy = std::make_shared<LuaLoader::ManifestPolicy>();
}
namespace LuaLoader { std::shared_ptr<const ManifestPolicy> GetManifestPolicy() { return policy; } }
namespace HookStatus { void RecordManifestRecovery(uint32_t, std::string, bool verified) { recovered = recovered || verified; } }
namespace CefInject { bool PushScript(const std::string&, int, bool) { return false; } }

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc < 2) return 2;
        auto root = std::filesystem::path(argv[1]) / (L"recovery-" + std::to_wstring(GetCurrentProcessId()));
        auto check = [](bool v, const char* message) { if (!v) throw std::runtime_error(message); };
        policy->trackedApps.insert(654320); policy->depots.insert(654321);
        ManifestUpdate::Request request{654320, 654321, 12345};
        check(DepotCachePublisher::AtomicWrite(root / L"steamui/index.html", "<html><head></head><body></body></html>"), "pristine HTML fixture");
        ManifestRetry::Prepare(root);
        std::string prepared;
        check(DepotCachePublisher::Read(root / L"lumacore/index.patched.html", 1024, prepared)
            && prepared.find("luma-manifest-retry.js") != std::string::npos, "companion HTML published before network bootstrap");
        ManifestRetry::Observed(request, 3);
        ManifestRetry::Published(request);
        ManifestRetry::Tick(root, true, 0);
        std::string body;
        check(DepotCachePublisher::Read(root / L"steamui/luma-manifest-retry.json", 16384, body), "recovery publication");
        auto json = nlohmann::json::parse(body);
        check(json["requests"].size() == 1, "one exact recovery command");
        const auto nonce = json["requests"][0]["nonce"].get<std::string>();
        ManifestRetry::Observed(request, 1);
        auto ack = root / L"lumacore/state" / ("manifest-ack-" + nonce + "-654320");
        check(DepotCachePublisher::AtomicWrite(ack, ""), "ack fixture");
        ManifestRetry::Tick(root, true, 0);
        check(recovered, "result before acknowledgement is still observed recovery");
        check(DepotCachePublisher::Read(root / L"steamui/luma-manifest-retry.json", 16384, body)
            && nlohmann::json::parse(body)["requests"].empty(), "successful recovery command removed");
        ManifestRetry::Stop(root);
        std::filesystem::remove_all(root);
        std::cout << "Manifest recovery ordering contracts passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
