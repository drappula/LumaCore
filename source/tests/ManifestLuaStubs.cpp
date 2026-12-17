// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "core/entry.h"
#include "runtime/ManifestFetch.h"
#include "runtime/HookStatus.h"
#include "runtime/Ticket.h"
#include "hooks/client/DecryptionKeyHook.h"
#include "hooks/ui/RemoveGame.h"
namespace ManifestFetch { void ClearCache() {} }
namespace HookStatus { void SetLuaCounts(uint64_t, uint64_t, uint64_t, uint64_t) {} }
namespace RemoveGame { void ApplyPendingLuaDeletions() {} }
namespace DecryptionKeyHook {
    std::string FindAcfPath(AppId_t) { return {}; }
    std::vector<uint8_t> GetCachedAppTicket(AppId_t) { return {}; }
}
namespace Ticket {
    bool WriteAppOwnershipTicket(AppId_t, const std::vector<uint8_t>&) { return false; }
    bool WriteEncryptedTicket(AppId_t, const std::vector<uint8_t>&) { return false; }
}
