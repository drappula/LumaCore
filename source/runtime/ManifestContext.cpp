// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "ManifestContext.h"
#include <atomic>
#include <map>
#include <mutex>

namespace {
    struct Parents { uint32_t parent, dlc; };
    using Map = std::map<std::pair<uint32_t, uint32_t>, Parents>;
    std::atomic<std::shared_ptr<const Map>> g_context{std::make_shared<const Map>()};
    std::mutex g_writer;
    struct Primary {
        bool hadPrimary = false, releasedEmpty = false;
        ManifestUpdate::Deadline emptySince{};
    };
    std::mutex g_primaryMutex;
    std::map<uint32_t, Primary> g_primary;
}
void ManifestContext::Observe(uint32_t app, std::span<const Depot> primary, std::span<const Depot> shared) {
    std::unique_lock lock(g_writer, std::try_to_lock);
    if (!lock || !app) return;
    auto copy = std::make_shared<Map>(*g_context.load());
    for (auto it = copy->begin(); it != copy->end();) {
        if (it->first.first == app) it = copy->erase(it); else ++it;
    }
    for (auto depots : {primary, shared}) for (auto depot : depots) {
        if (copy->size() >= 32768) break;
        if (depot.id) (*copy)[{app, depot.id}] = {depot.parent, depot.dlc};
    }
    g_context.store(std::move(copy));
}
bool ManifestContext::Eligible(const LuaLoader::ManifestPolicy& policy, const ManifestUpdate::Request& r) {
    auto context = g_context.load();
    auto it = context->find({r.appId, r.depotId});
    if (it != context->end()) {
        if (it->second.dlc && policy.steamProvided.contains(it->second.dlc)) return false;
        return policy.Eligible(r.appId, r.depotId, it->second.parent);
    }
    return policy.Eligible(r.appId, r.depotId);
}
bool ManifestContext::RejectEmptyPrimary(uint32_t app, bool enabled, bool managed, bool empty) {
    if (!managed || !app) return false;
    std::unique_lock lock(g_primaryMutex, std::try_to_lock);
    if (!lock) return false;
    if (!g_primary.contains(app) && g_primary.size() >= 4096) return false;
    auto& state = g_primary[app];
    if (!empty) { state = {true, false, {}}; return false; }
    if (!enabled) return false;
    if (!state.hadPrimary || state.releasedEmpty) return false;
    auto now = ManifestUpdate::Clock::now();
    if (state.emptySince == ManifestUpdate::Deadline{}) state.emptySince = now;
    if (now - state.emptySince < std::chrono::seconds(30)) return true;
    state.releasedEmpty = true;
    return false;
}
