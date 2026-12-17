// LumaCore — Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

// Local, account-owned achievement record.
//
// Steam's own UserGameStats_<account>_<appid>.bin is emptied by the client for
// apps the account does not own, and the CM returns an empty user-state reply
// for those apps. This ledger is LumaCore-owned, lives under <Steam>\lumacore,
// and records only what the game actually committed through the wire. It is
// the source of truth used to rebuild the library achievement page.
namespace AchievementLedger {

struct SchemaEntry {
    uint32_t key = 0;       // internal_key = bucket * 256 + bit
    uint32_t groupid = 0;
};

struct Schema {
    std::vector<SchemaEntry> entries;
    std::vector<uint32_t>    groups;
    int32_t                  version = 0;
    uint32_t                 hash = 0;
    bool                     valid = false;
};

// Called with the schema captured from Player.GetGameAchievements#1.
void StoreSchema(uint32_t appId, const Schema& schema);
bool GetSchema(uint32_t appId, Schema& out);
bool HasSchema(uint32_t appId);

// Loads (once) the ledger for this account/app from disk. Subsequent calls
// are served from the in-memory copy until SaveLedger is called.
bool EnsureLoaded(uint32_t accountId, uint32_t appId);
bool HasLedger(uint32_t accountId, uint32_t appId);

// Records an unlock. `key` is internal_key (bucket * 256 + bit), `when` is a
// unix timestamp. The earliest time wins when a bit is seen again.
void RecordUnlock(uint32_t accountId, uint32_t appId, uint32_t key, uint32_t when);
bool GetUnlockTime(uint32_t accountId, uint32_t appId, uint32_t key, uint32_t& when);

// Stores the last value of a stat bucket from a 5466 commit. The schema is
// needed to tell achievement buckets from counters, so raw values are kept
// and resolved when the achievement page is rebuilt.
void RecordStatValue(uint32_t accountId, uint32_t appId, uint32_t bucket, uint32_t value);
bool GetStatValue(uint32_t accountId, uint32_t appId, uint32_t bucket, uint32_t& value);

// Removes every unlock for an app (used when a game sends explicit_reset).
void ClearApp(uint32_t accountId, uint32_t appId);

// Persists the in-memory ledger atomically. No-op when nothing changed.
void SaveLedger(uint32_t accountId, uint32_t appId);

// Last decision reason, for diagnostics.
const char* LastReason();

// Converts a SteamID64 to its account id. Returns 0 for a non-individual id.
uint32_t AccountIdFromSteamId(uint64_t steamId);

} // namespace AchievementLedger
