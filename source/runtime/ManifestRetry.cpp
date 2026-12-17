// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "ManifestRetry.h"
#include "ManifestRetryScript.h"
#include "DepotCachePublisher.h"
#include "HookStatus.h"
#include "hooks/ui/CefInject.h"
#include "config/LuaLoader.h"
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <windows.h>

namespace {
    using namespace ManifestUpdate;
    struct Entry {
        Request request;
        bool published = false, failed = false, issued = false, acknowledged = false, succeeded = false;
        int64_t failedEpoch = 0;
        Deadline expires = Clock::now() + std::chrono::minutes(30);
        std::string nonce;
    };
    std::mutex g_mutex;
    std::map<std::pair<uint32_t, uint64_t>, Entry> g_entries;
    uint64_t g_serial = 0;
    Deadline g_lastPush{};
    std::string g_lastBody;
    int64_t Epoch() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
}
void ManifestRetry::Prepare(const std::filesystem::path& root) {
    DeleteFileW((root / L"lumacore/state/manifest-companion-ready").c_str());
    DepotCachePublisher::AtomicWrite(root / L"steamui/luma-manifest-retry.js", kManifestRetryScript);
    DepotCachePublisher::AtomicWrite(root / L"steamui/luma-manifest-retry.json", "{\"enabled\":false,\"requests\":[]}");
    std::string html;
    if (DepotCachePublisher::Read(root / L"steamui/index.html", 1024u * 1024u, html)) {
        auto at = html.find("</head>");
        if (at != html.npos) {
            html.insert(at, "<script defer src=\"/luma-manifest-retry.js\"></script>");
            DepotCachePublisher::AtomicWrite(root / L"lumacore/index.patched.html", html);
        }
    }
}
void ManifestRetry::Published(const Request& r) {
    std::lock_guard lock(g_mutex);
    auto key = std::make_pair(r.depotId, r.gid);
    if (!g_entries.contains(key) && g_entries.size() >= 128) return;
    auto& entry = g_entries[key]; entry.request = r; entry.published = true;
}
void ManifestRetry::Observed(const Request& r, int32_t result) {
    std::lock_guard lock(g_mutex);
    auto key = std::make_pair(r.depotId, r.gid);
    auto it = g_entries.find(key);
    if (result == 1) {
        if (it != g_entries.end()) {
            if (it->second.issued && !it->second.succeeded) {
                it->second.succeeded = true;
                it->second.expires = Clock::now() + std::chrono::seconds(10);
            } else if (!it->second.issued) g_entries.erase(it);
        }
    } else if (result == 3) {
        if (it == g_entries.end() && g_entries.size() >= 128) return;
        auto& entry = g_entries[key]; entry.request = r; entry.failed = true; entry.failedEpoch = Epoch();
    }
}
void ManifestRetry::Tick(const std::filesystem::path& root, bool enabled, int port) {
    static bool readinessReported = false;
    if (enabled) {
        std::error_code ec;
        bool ready = std::filesystem::is_regular_file(root / L"lumacore/state/manifest-companion-ready", ec);
        if (!readinessReported || !ready) {
            HookStatus::RecordManifestRecovery(0, ready ? "companion-ready" : "companion-unavailable", false);
            readinessReported = ready;
        }
    }
    nlohmann::json requests = nlohmann::json::array();
    {
        std::lock_guard lock(g_mutex);
        auto policy = LuaLoader::GetManifestPolicy();
        for (auto it = g_entries.begin(); it != g_entries.end();) {
            auto& entry = it->second;
            if (entry.expires <= Clock::now() || !enabled || !policy->Eligible(entry.request.appId, entry.request.depotId)) { it = g_entries.erase(it); continue; }
            ++it;
            if (!entry.failed || !entry.published || requests.size() >= 32) continue;
            if (!entry.issued) {
                entry.nonce = std::to_string(GetCurrentProcessId()) + "-" + std::to_string(++g_serial);
                entry.issued = true;
                HookStatus::RecordManifestRecovery(entry.request.appId, "awaiting-steam-ui", false);
            }
            auto ack = root / L"lumacore/state" / std::filesystem::path("manifest-ack-" + entry.nonce + "-" + std::to_string(entry.request.appId));
            std::error_code ec;
            if (std::filesystem::is_regular_file(ack, ec)) {
                entry.acknowledged = true;
                std::filesystem::remove(ack, ec);
                HookStatus::RecordManifestRecovery(entry.request.appId, "resume-requested", false);
            }
            if (entry.succeeded) {
                if (entry.acknowledged) HookStatus::RecordManifestRecovery(entry.request.appId, "reacquired", true);
                entry.failed = !entry.acknowledged;
                continue;
            }
            if (entry.acknowledged) continue;
            requests.push_back({{"app_id", entry.request.appId}, {"nonce", entry.nonce},
                {"failed_epoch", entry.failedEpoch},
                {"expires_epoch", Epoch() + std::chrono::duration_cast<std::chrono::seconds>(entry.expires - Clock::now()).count()}});
        }
    }
    auto body = nlohmann::json{{"enabled", enabled}, {"requests", requests}}.dump();
    if (body != g_lastBody && DepotCachePublisher::AtomicWrite(root / L"steamui/luma-manifest-retry.json", body)) g_lastBody = body;
    // Existing explicit DevTools configuration can deliver to an already-open
    // shared context. Normal startup uses the webhelper HTML redirect.
    if (enabled && port > 0 && Clock::now() - g_lastPush > std::chrono::seconds(30)) {
        g_lastPush = Clock::now(); CefInject::PushScript(kManifestRetryScript, port, false);
    }
}
void ManifestRetry::Stop(const std::filesystem::path& root) {
    DepotCachePublisher::AtomicWrite(root / L"steamui/luma-manifest-retry.json", "{\"enabled\":false,\"requests\":[]}");
}
