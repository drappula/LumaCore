// LumaCore — Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#pragma once

#include <cstdint>

namespace NetPacket::Handlers::AchievementUi {

// Observers for the newer library achievement page. Requests are never
// modified; the user-state reply is rebuilt from the local ledger.
void OnSendSchema(const uint8_t* pBody, uint32_t cbBody,
                  const uint8_t* pHdr, uint32_t cbHdr);
void OnSendUser(const uint8_t* pBody, uint32_t cbBody,
                const uint8_t* pHdr, uint32_t cbHdr);

void OnRecvSchema(const uint8_t* pHdr, uint32_t cbHdr,
                  const uint8_t* pBody, uint32_t cbBody);
void OnRecvUser(const uint8_t* pHdr, uint32_t cbHdr,
                const uint8_t* pBody, uint32_t cbBody);

// WebUI variant of the same page (Achievements.* service methods).
void OnSendAchievementsInfo(const uint8_t* pBody, uint32_t cbBody,
                            const uint8_t* pHdr, uint32_t cbHdr);
void OnRecvAchievementsInfo(const uint8_t* pHdr, uint32_t cbHdr,
                            const uint8_t* pBody, uint32_t cbBody);
void OnSendAchievementsUser(const uint8_t* pBody, uint32_t cbBody,
                            const uint8_t* pHdr, uint32_t cbHdr);
void OnRecvAchievementsUser(const uint8_t* pHdr, uint32_t cbHdr,
                            const uint8_t* pBody, uint32_t cbBody);

// Captures the game's own stat commits into the account's ledger.
void OnStoreUserStats2(const uint8_t* pBody, uint32_t cbBody);

} // namespace NetPacket::Handlers::AchievementUi
