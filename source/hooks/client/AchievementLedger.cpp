// LumaCore — Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#include "hooks/client/AchievementLedger.h"
#include "core/entry.h"
#include "runtime/Logger.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <utility>

namespace AchievementLedger {
namespace {

constexpr const char* kFormat = "lumacore-achievement-ledger-v1";
constexpr uint64_t kIndividualBase = 76561197960265728ull;

struct Ledger {
    bool          loaded = false;
    bool          dirty = false;
    std::unordered_map<uint32_t, uint32_t> unlocks; // internal_key -> unix time
    std::unordered_map<uint32_t, uint32_t> stats;   // bucket -> last stat value
};

std::mutex g_mu;
std::unordered_map<uint32_t, Schema> g_schemas;                       // appId -> schema
std::unordered_map<uint64_t, Ledger> g_ledgers;                       // (account<<32|app) -> ledger
const char* g_reason = "idle";

uint64_t Key(uint32_t accountId, uint32_t appId) {
    return (static_cast<uint64_t>(accountId) << 32) | appId;
}

std::string Dir() {
    if (!SteamInstallPath[0]) return {};
    return std::string(SteamInstallPath) + "\\lumacore\\achievements";
}

std::string LedgerPath(uint32_t accountId, uint32_t appId) {
    const std::string dir = Dir();
    if (dir.empty()) return {};
    return dir + "\\" + std::to_string(accountId) + "_" + std::to_string(appId) + ".json";
}

// Callers hold g_mu (or set it on a path that does not need the lock).
void SetReasonLocked(const char* reason) { g_reason = reason; }

// Minimal, strict reader for the fixed shape this module writes. Unknown
// fields and whitespace are tolerated; a malformed file is treated as empty
// rather than trusted.
bool ParseSection(const std::string& text, const char* field,
                  std::unordered_map<uint32_t, uint32_t>& out) {
    const auto found = text.find(field);
    if (found == std::string::npos) return true;
    const auto open = text.find('{', found);
    if (open == std::string::npos) return false;
    const auto close = text.find('}', open);
    if (close == std::string::npos) return false;

    size_t pos = open + 1;
    while (pos < close) {
        pos = text.find('"', pos);
        if (pos == std::string::npos || pos >= close) break;
        const size_t keyEnd = text.find('"', pos + 1);
        if (keyEnd == std::string::npos || keyEnd >= close) break;
        const size_t colon = text.find(':', keyEnd + 1);
        if (colon == std::string::npos || colon >= close) break;
        size_t valueStart = colon + 1;
        while (valueStart < close && text[valueStart] == ' ') ++valueStart;
        size_t valueEnd = valueStart;
        while (valueEnd < close && text[valueEnd] >= '0' && text[valueEnd] <= '9') ++valueEnd;
        if (valueEnd > valueStart) {
            try {
                const uint32_t key = static_cast<uint32_t>(std::stoul(text.substr(pos + 1, keyEnd - pos - 1)));
                const uint32_t value = static_cast<uint32_t>(std::stoul(text.substr(valueStart, valueEnd - valueStart)));
                if (key) out[key] = value;
            } catch (...) {
                // Skip malformed entries; the rest of the file is still usable.
            }
        }
        pos = text.find(',', valueEnd);
        if (pos == std::string::npos || pos >= close) break;
        ++pos;
    }
    return true;
}

bool ParseLedger(const std::string& text, Ledger& out) {
    const auto format = text.find("\"format\"");
    if (format == std::string::npos || text.find(kFormat, format) == std::string::npos)
        return false;
    return ParseSection(text, "\"unlocks\"", out.unlocks)
        && ParseSection(text, "\"stats\"", out.stats);
}

template <typename Map>
void WriteSection(std::ostringstream& out, const char* name, const Map& values) {
    out << ",\"" << name << "\":{";
    bool first = true;
    for (const auto& entry : values) {
        if (!first) out << ',';
        first = false;
        out << '"' << entry.first << "\":" << entry.second;
    }
    out << '}';
}

std::string Serialize(uint32_t accountId, uint32_t appId, const Ledger& ledger) {
    std::ostringstream out;
    out << "{\"format\":\"" << kFormat << "\",\"account_id\":" << accountId
        << ",\"app_id\":" << appId;
    WriteSection(out, "unlocks", ledger.unlocks);
    WriteSection(out, "stats", ledger.stats);
    out << "}\n";
    return out.str();
}

bool AtomicWrite(const std::string& path, const std::string& body) {
    if (path.empty()) return false;
    std::error_code ec;
    const auto fsPath = std::filesystem::path(path);
    std::filesystem::create_directories(fsPath.parent_path(), ec);
    if (ec) return false;

    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(body.data(), static_cast<std::streamsize>(body.size()));
        f.flush();
        if (!f) return false;
    }
    if (MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
        return true;
    const DWORD err = GetLastError();
    if (err == ERROR_ACCESS_DENIED || err == ERROR_FILE_NOT_FOUND) {
        SetFileAttributesA(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileA(path.c_str());
        if (MoveFileA(tmp.c_str(), path.c_str())) return true;
    }
    DeleteFileA(tmp.c_str());
    return false;
}

} // namespace

uint32_t AccountIdFromSteamId(uint64_t steamId) {
    if (steamId < kIndividualBase) return 0;
    const uint64_t delta = steamId - kIndividualBase;
    return delta > 0xFFFFFFFFull ? 0 : static_cast<uint32_t>(delta);
}

void StoreSchema(uint32_t appId, const Schema& schema) {
    if (!appId || !schema.valid || schema.entries.empty()) return;
    std::lock_guard<std::mutex> lock(g_mu);
    g_schemas[appId] = schema;
}

bool GetSchema(uint32_t appId, Schema& out) {
    std::lock_guard<std::mutex> lock(g_mu);
    const auto it = g_schemas.find(appId);
    if (it == g_schemas.end() || !it->second.valid) return false;
    out = it->second;
    return true;
}

bool HasSchema(uint32_t appId) {
    std::lock_guard<std::mutex> lock(g_mu);
    const auto it = g_schemas.find(appId);
    return it != g_schemas.end() && it->second.valid && !it->second.entries.empty();
}

bool EnsureLoaded(uint32_t accountId, uint32_t appId) {
    // Take the lock before touching g_reason: LastReason() reads it under the
    // same mutex, and the no-account path used to write it unguarded.
    std::lock_guard<std::mutex> lock(g_mu);
    if (!accountId || !appId) {
        SetReasonLocked("no-account");
        return false;
    }
    const uint64_t k = Key(accountId, appId);
    if (g_ledgers[k].loaded) return true;

    Ledger& ledger = g_ledgers[k];
    const std::string path = LedgerPath(accountId, appId);
    std::ifstream f(std::filesystem::path(path), std::ios::binary);
    if (f.is_open()) {
        std::ostringstream ss;
        ss << f.rdbuf();
        ParseLedger(ss.str(), ledger);
    }
    ledger.loaded = true;
    SetReasonLocked(f.is_open() ? "ledger-loaded" : "ledger-new");
    return true;
}

bool HasLedger(uint32_t accountId, uint32_t appId) {
    std::lock_guard<std::mutex> lock(g_mu);
    const auto it = g_ledgers.find(Key(accountId, appId));
    return it != g_ledgers.end() && it->second.loaded;
}

void RecordUnlock(uint32_t accountId, uint32_t appId, uint32_t key, uint32_t when) {
    if (!accountId || !appId || !key) return;
    if (!EnsureLoaded(accountId, appId)) return;

    std::lock_guard<std::mutex> lock(g_mu);
    Ledger& ledger = g_ledgers[Key(accountId, appId)];
    const auto it = ledger.unlocks.find(key);
    if (it != ledger.unlocks.end()) {
        // Keep the earliest date; never overwrite a real time with a fallback.
        if (it->second && when && when < it->second) {
            it->second = when;
            ledger.dirty = true;
        }
        return;
    }
    ledger.unlocks.emplace(key, when ? when : static_cast<uint32_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count()));
    ledger.dirty = true;
}

bool GetUnlockTime(uint32_t accountId, uint32_t appId, uint32_t key, uint32_t& when) {
    std::lock_guard<std::mutex> lock(g_mu);
    const auto it = g_ledgers.find(Key(accountId, appId));
    if (it == g_ledgers.end()) return false;
    const auto found = it->second.unlocks.find(key);
    if (found == it->second.unlocks.end()) return false;
    when = found->second;
    return true;
}

void RecordStatValue(uint32_t accountId, uint32_t appId, uint32_t bucket, uint32_t value) {
    if (!accountId || !appId || !bucket) return;
    if (!EnsureLoaded(accountId, appId)) return;
    std::lock_guard<std::mutex> lock(g_mu);
    Ledger& ledger = g_ledgers[Key(accountId, appId)];
    const auto it = ledger.stats.find(bucket);
    if (it != ledger.stats.end() && it->second == value) return;
    ledger.stats[bucket] = value;
    ledger.dirty = true;
}

bool GetStatValue(uint32_t accountId, uint32_t appId, uint32_t bucket, uint32_t& value) {
    std::lock_guard<std::mutex> lock(g_mu);
    const auto it = g_ledgers.find(Key(accountId, appId));
    if (it == g_ledgers.end()) return false;
    const auto found = it->second.stats.find(bucket);
    if (found == it->second.stats.end()) return false;
    value = found->second;
    return true;
}

void ClearApp(uint32_t accountId, uint32_t appId) {
    std::lock_guard<std::mutex> lock(g_mu);
    auto it = g_ledgers.find(Key(accountId, appId));
    if (it == g_ledgers.end()) return;
    if (it->second.unlocks.empty() && it->second.stats.empty()) return;
    it->second.unlocks.clear();
    it->second.stats.clear();
    it->second.dirty = true;
}

void SaveLedger(uint32_t accountId, uint32_t appId) {
    std::string body;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        auto it = g_ledgers.find(Key(accountId, appId));
        if (it == g_ledgers.end() || !it->second.dirty) return;
        it->second.dirty = false;
        body = Serialize(accountId, appId, it->second);
    }
    if (!AtomicWrite(LedgerPath(accountId, appId), body))
        LOG_ACHIEVEMENT_WARN("AchievementLedger: failed to save {} / {}", accountId, appId);
}

const char* LastReason() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_reason;
}

} // namespace AchievementLedger
