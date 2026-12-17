// LumaCore — Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#include "hooks/client/NetPacket_AchievementUi.h"
#include "hooks/client/AchievementLedger.h"
#include "hooks/client/NetPacket.h"
#include "config/LuaLoader.h"
#include "runtime/HookStatus.h"
#include "runtime/Logger.h"

#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

namespace NetPacket::Handlers::AchievementUi {
namespace {

struct Pending {
    uint32_t appId = 0;
    uint64_t steamId = 0;
};

std::mutex g_pendingMutex;
std::unordered_map<uint64_t, Pending> g_pending;

uint64_t JobIdFromHeader(const uint8_t* pHdr, uint32_t cbHdr, bool source) {
    if (!pHdr || cbHdr == 0) return 0;
    CMsgProtoBufHeader hdr;
    if (!hdr.ParseFromArray(pHdr, cbHdr)) return 0;
    if (source)
        return hdr.has_jobid_source() ? hdr.jobid_source() : 0;
    return hdr.has_jobid_target() ? hdr.jobid_target() : 0;
}

void Remember(uint64_t jobId, const Pending& pending) {
    if (!jobId) return;
    std::lock_guard<std::mutex> lock(g_pendingMutex);
    g_pending[jobId] = pending;
    // A page open issues at most a handful of paired calls; keep the map tiny.
    if (g_pending.size() > 64) g_pending.clear();
}

bool Take(uint64_t jobId, Pending& out) {
    if (!jobId) return false;
    std::lock_guard<std::mutex> lock(g_pendingMutex);
    const auto it = g_pending.find(jobId);
    if (it == g_pending.end()) return false;
    out = it->second;
    g_pending.erase(it);
    return true;
}

} // namespace

void OnSendSchema(const uint8_t* pBody, uint32_t cbBody,
                  const uint8_t* pHdr, uint32_t cbHdr) {
    CPlayer_GetGameAchievements_Request req;
    if (!req.ParseFromArray(pBody, cbBody)) return;
    Pending pending;
    pending.appId = req.appid();
    Remember(JobIdFromHeader(pHdr, cbHdr, true), pending);
    LOG_PKTRT_DEBUG("{{\"evt\":\"AchievementUi\",\"act\":\"send\",\"sub\":\"schema\",\"appId\":{}}}",
                    pending.appId);
}

void OnSendUser(const uint8_t* pBody, uint32_t cbBody,
                const uint8_t* pHdr, uint32_t cbHdr) {
    CPlayer_GetUserAchievements_Request req;
    if (!req.ParseFromArray(pBody, cbBody)) return;
    Pending pending;
    pending.appId = req.appid();
    pending.steamId = req.steamid();
    Remember(JobIdFromHeader(pHdr, cbHdr, true), pending);
    LOG_PKTRT_DEBUG("{{\"evt\":\"AchievementUi\",\"act\":\"send\",\"sub\":\"user\",\"appId\":{},\"steamId\":{}}}",
                    pending.appId, pending.steamId);
}

void OnRecvSchema(const uint8_t* pHdr, uint32_t cbHdr,
                  const uint8_t* pBody, uint32_t cbBody) {
    Pending pending;
    if (!Take(JobIdFromHeader(pHdr, cbHdr, false), pending) || !pending.appId) return;

    CPlayer_GetGameAchievements_Response resp;
    if (!resp.ParseFromArray(pBody, cbBody)) {
        LOG_PKTRT_WARN("{{{{\"evt\":\"AchievementUi\",\"act\":\"recv\",\"sub\":\"schema\",\"err\":\"parse-fail\"}}}}");
        return;
    }
    // A hash-only reply must not wipe a good capture.
    if (resp.achievements_size() == 0) return;

    AchievementLedger::Schema schema;
    schema.version = resp.schema_version();
    schema.hash = resp.schema_hash();
    schema.entries.reserve(static_cast<size_t>(resp.achievements_size()));
    for (const auto& a : resp.achievements()) {
        if (!a.has_internal_key()) continue;
        AchievementLedger::SchemaEntry entry;
        entry.key = a.internal_key();
        entry.groupid = a.groupid();
        schema.entries.push_back(entry);
    }
    schema.groups.reserve(static_cast<size_t>(resp.groups_size()));
    for (const auto& g : resp.groups()) {
        if (g.has_groupid()) schema.groups.push_back(g.groupid());
    }
    if (schema.entries.empty()) return;
    schema.valid = true;
    AchievementLedger::StoreSchema(pending.appId, schema);
    LOG_PKTRT_INFO("{{\"evt\":\"AchievementUi\",\"act\":\"recv\",\"sub\":\"schema\",\"appId\":{},\"entries\":{}}}",
                   pending.appId, schema.entries.size());
}

void OnRecvUser(const uint8_t* pHdr, uint32_t cbHdr,
                const uint8_t* pBody, uint32_t cbBody) {
    Pending pending;
    const bool matched = Take(JobIdFromHeader(pHdr, cbHdr, false), pending);
    if (!matched || !pending.appId || !pending.steamId) {
        HookStatus::RecordStatsState(0, "Player.GetUserAchievements", 0, 0,
                                     "no-job", -1, "skipped");
        return;
    }

    const uint32_t appId = pending.appId;
    const uint32_t accountId = AchievementLedger::AccountIdFromSteamId(pending.steamId);
    AchievementLedger::EnsureLoaded(accountId, appId);

    AchievementLedger::Schema schema;
    if (!AchievementLedger::GetSchema(appId, schema)) {
        HookStatus::RecordStatsState(appId, "Player.GetUserAchievements", 0, 0,
                                     "no-schema", -1, "passthrough");
        LOG_PKTRT_DEBUG("{{\"evt\":\"AchievementUi\",\"act\":\"recv\",\"sub\":\"user\",\"skip\":\"no-schema\",\"appId\":{}}}", appId);
        return; // fail open: leave Valve's reply alone
    }

    CMsgProtoBufHeader hdr;
    if (!hdr.ParseFromArray(pHdr, cbHdr)) return;
    CPlayer_GetUserAchievements_Response valve;
    if (!valve.ParseFromArray(pBody, cbBody)) return;

    CPlayer_GetUserAchievements_Response rebuilt;
    rebuilt.set_schema_version(valve.schema_version());
    rebuilt.set_schema_hash(valve.schema_hash());

    // Keep anything Valve actually sent. The CM normally sends an empty state
    // for an unowned app, but when it does return unlocks they are still the
    // account's own data and must not be discarded.
    std::unordered_map<uint32_t, std::pair<bool, uint32_t>> valveState;
    for (const auto& a : valve.achievements()) {
        if (a.has_internal_key())
            valveState[a.internal_key()] = {a.unlocked(), a.unlock_time()};
    }

    for (const auto& entry : schema.entries) {
        auto* out = rebuilt.add_achievements();
        out->set_internal_key(entry.key);
        bool unlocked = false;
        uint32_t when = 0;
        uint32_t value = 0;
        const uint32_t bucket = entry.key / 256u;
        const uint32_t bit = entry.key % 256u;
        if (bit < 32 && AchievementLedger::GetStatValue(accountId, appId, bucket, value)
            && (value & (1u << bit))) {
            unlocked = true;
            if (!AchievementLedger::GetUnlockTime(accountId, appId, entry.key, when)) when = 0;
        }
        if (!unlocked) {
            const auto it = valveState.find(entry.key);
            if (it != valveState.end() && it->second.first) {
                unlocked = true;
                when = it->second.second;
            }
        }
        if (unlocked) {
            out->set_unlocked(true);
            if (when) out->set_unlock_time(when);
        }
        // Presence matters: an entry without progress_float draws a blank row.
        out->set_progress_float(0.0f);
    }
    for (uint32_t groupid : schema.groups) {
        auto* out = rebuilt.add_groups();
        out->set_groupid(groupid);
        out->set_is_achievable(true);
    }

    const size_t newBodyLen = rebuilt.ByteSizeLong();
    if (newBodyLen > kBodyCap) {
        HookStatus::RecordStatsState(appId, "Player.GetUserAchievements", 0, 0,
                                     "too-large", -1, "passthrough");
        return;
    }

    // The account does not own the app; the page is not denied, it simply has
    // no server-side data. Rebuild as OK.
    hdr.set_eresult(static_cast<int32_t>(k_EResultOK));
    const size_t newHdrLen = hdr.ByteSizeLong();
    if (newHdrLen > kHdrCap || !hdr.SerializeToArray(s_rx.Hdr, kHdrCap)) return;
    if (!rebuilt.SerializeToArray(s_rx.Body, kBodyCap)) return;

    s_rx.HdrLen = static_cast<uint32_t>(newHdrLen);
    s_rx.BodyLen = static_cast<uint32_t>(newBodyLen);
    s_rx.PatchHdr = true;
    s_rx.PatchBody = true;

    AchievementLedger::SaveLedger(accountId, appId);
    HookStatus::RecordStatsState(appId, "Player.GetUserAchievements", 0, 0,
                                 "ledger-rebuild", -1, "rebuilt");
    LOG_PKTRT_INFO("{{\"evt\":\"AchievementUi\",\"act\":\"recv\",\"sub\":\"user\",\"appId\":{},\"entries\":{},\"reason\":\"{}\"}}",
                   appId, rebuilt.achievements_size(), AchievementLedger::LastReason());
}

// ── WebUI achievement page (Achievements.* service methods) ─────────
// Same idea as the Player.* pair: the response for an unowned app is empty.
// The account is carried in the protobuf header instead of the request body.

void OnSendAchievementsInfo(const uint8_t* pBody, uint32_t cbBody,
                            const uint8_t* pHdr, uint32_t cbHdr) {
    CAchievements_GetInfo_Request req;
    if (!req.ParseFromArray(pBody, cbBody)) return;
    Pending pending;
    pending.appId = static_cast<uint32_t>(req.gameid());
    Remember(JobIdFromHeader(pHdr, cbHdr, true), pending);
}

void OnRecvAchievementsInfo(const uint8_t* pHdr, uint32_t cbHdr,
                            const uint8_t* pBody, uint32_t cbBody) {
    Pending pending;
    if (!Take(JobIdFromHeader(pHdr, cbHdr, false), pending) || !pending.appId) return;

    CAchievements_GetInfo_Response resp;
    if (!resp.ParseFromArray(pBody, cbBody) || resp.achievements_size() == 0) return;

    AchievementLedger::Schema schema;
    schema.entries.reserve(static_cast<size_t>(resp.achievements_size()));
    for (const auto& a : resp.achievements()) {
        if (!a.has_id() || a.id().empty()) continue;
        try {
            AchievementLedger::SchemaEntry entry;
            entry.key = static_cast<uint32_t>(std::stoul(a.id()));
            if (entry.key) schema.entries.push_back(entry);
        } catch (...) {
            // A non-numeric id is not an internal key; skip it.
        }
    }
    if (schema.entries.empty()) return;
    schema.valid = true;
    AchievementLedger::StoreSchema(pending.appId, schema);
}

void OnSendAchievementsUser(const uint8_t* pBody, uint32_t cbBody,
                            const uint8_t* pHdr, uint32_t cbHdr) {
    CAchievements_GetUserAchievements_Request req;
    if (!req.ParseFromArray(pBody, cbBody)) return;
    Pending pending;
    pending.appId = static_cast<uint32_t>(req.gameid());
    Remember(JobIdFromHeader(pHdr, cbHdr, true), pending);
}

void OnRecvAchievementsUser(const uint8_t* pHdr, uint32_t cbHdr,
                            const uint8_t* pBody, uint32_t cbBody) {
    Pending pending;
    if (!Take(JobIdFromHeader(pHdr, cbHdr, false), pending) || !pending.appId) {
        HookStatus::RecordStatsState(0, "Achievements.GetUserAchievements", 0, 0,
                                     "no-job", -1, "skipped");
        return;
    }

    CMsgProtoBufHeader hdr;
    if (!hdr.ParseFromArray(pHdr, cbHdr)) return;
    const uint32_t accountId = AchievementLedger::AccountIdFromSteamId(
        hdr.has_steamid() ? hdr.steamid() : pending.steamId);
    AchievementLedger::EnsureLoaded(accountId, pending.appId);

    AchievementLedger::Schema schema;
    if (!AchievementLedger::GetSchema(pending.appId, schema)) {
        HookStatus::RecordStatsState(pending.appId, "Achievements.GetUserAchievements", 0, 0,
                                     "no-schema", -1, "passthrough");
        return;
    }

    CAchievements_GetUserAchievements_Response valve;
    if (!valve.ParseFromArray(pBody, cbBody)) return;
    CAchievements_GetUserAchievements_Response rebuilt;
    rebuilt.set_schema_version(valve.schema_version());

    std::unordered_map<uint32_t, std::pair<bool, uint32_t>> valveState;
    for (const auto& a : valve.achievements()) {
        if (a.has_internal_key())
            valveState[a.internal_key()] = {a.unlocked(), a.unlock_time()};
    }

    for (const auto& entry : schema.entries) {
        auto* out = rebuilt.add_achievements();
        out->set_internal_key(entry.key);
        bool unlocked = false;
        uint32_t when = 0;
        uint32_t value = 0;
        const uint32_t bucket = entry.key / 256u;
        const uint32_t bit = entry.key % 256u;
        if (bit < 32 && AchievementLedger::GetStatValue(accountId, pending.appId, bucket, value)
            && (value & (1u << bit))) {
            unlocked = true;
            if (!AchievementLedger::GetUnlockTime(accountId, pending.appId, entry.key, when)) when = 0;
        }
        if (!unlocked) {
            const auto it = valveState.find(entry.key);
            if (it != valveState.end() && it->second.first) {
                unlocked = true;
                when = it->second.second;
            }
        }
        if (unlocked) {
            out->set_unlocked(true);
            if (when) out->set_unlock_time(when);
        }
        out->set_progress_float(0.0f);
    }
    // Valve's groups are public game data; keep them when present.
    for (const auto& g : valve.groups())
        *rebuilt.add_groups() = g;
    for (uint32_t groupid : schema.groups) {
        auto* out = rebuilt.add_groups();
        out->set_groupid(groupid);
        out->set_is_achievable(true);
    }

    const size_t newBodyLen = rebuilt.ByteSizeLong();
    if (newBodyLen > kBodyCap) return;
    hdr.set_eresult(static_cast<int32_t>(k_EResultOK));
    const size_t newHdrLen = hdr.ByteSizeLong();
    if (newHdrLen > kHdrCap || !hdr.SerializeToArray(s_rx.Hdr, kHdrCap)) return;
    if (!rebuilt.SerializeToArray(s_rx.Body, kBodyCap)) return;
    s_rx.HdrLen = static_cast<uint32_t>(newHdrLen);
    s_rx.BodyLen = static_cast<uint32_t>(newBodyLen);
    s_rx.PatchHdr = true;
    s_rx.PatchBody = true;

    AchievementLedger::SaveLedger(accountId, pending.appId);
    HookStatus::RecordStatsState(pending.appId, "Achievements.GetUserAchievements", 0, 0,
                                 "ledger-rebuild", -1, "rebuilt");
}

void OnStoreUserStats2(const uint8_t* pBody, uint32_t cbBody) {
    CMsgClientStoreUserStats2 req;
    if (!req.ParseFromArray(pBody, cbBody) || !req.has_game_id()) return;

    const uint32_t appId = static_cast<uint32_t>(req.game_id());
    if (!LuaLoader::IsStatsManagedApp(appId)) return;
    // Field 5 is explicit_reset in the current client (LumaCore's older proto
    // names it schema_local_version; both are a varint at the same slot).
    const bool explicitReset = req.schema_local_version() != 0;
    uint64_t steamId = req.has_settee_steam_id() ? req.settee_steam_id()
                                                  : req.settor_steam_id();
    const uint32_t accountId = AchievementLedger::AccountIdFromSteamId(steamId);
    if (!accountId || !appId) return;

    if (explicitReset) {
        AchievementLedger::ClearApp(accountId, appId);
        AchievementLedger::SaveLedger(accountId, appId);
        return;
    }

    AchievementLedger::EnsureLoaded(accountId, appId);
    // Store raw bucket values. Whether a bucket is an achievement bitfield or
    // a plain counter can only be decided with the schema, which may not have
    // been seen yet while the game is running; it is resolved at page rebuild.
    for (const auto& stat : req.stats())
        AchievementLedger::RecordStatValue(accountId, appId, stat.stat_id(), stat.stat_value());
    AchievementLedger::SaveLedger(accountId, appId);
}

} // namespace NetPacket::Handlers::AchievementUi
