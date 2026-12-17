// LumaCore — Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#pragma once

#include <cstddef>
#include <cstdint>

#include "Steam/Structs.h"

// ---------------------------------------------------------------------------
// SteamUI app-overview policy: the decisions, with no logger, no shared state
// and no Windows calls, so the unit suite exercises the real thing.
//
// Why this exists
// ---------------
// The library card's action button ("PLAY" vs "PURCHASE") is not drawn from
// the license answer alone. SteamUI builds a CSteamApp per library root,
// copies `OwnershipFlags` into the CAppOverview it ships to the webhelper, and
// the React tree renders the button from that copy. Recent Steam betas
// recompute the flag on every fill and land on "not owned" for an app that
// LumaCore only makes licensed at the steamclient layer, so the card reads
// PURCHASE while the app is installed, launchable and in the library.
//
// The repair is a single bit, written where Steam itself writes it: inside
// FillInAppOverview, after the client filled the object and before it is
// copied into the overview. Nothing else in the struct is touched, so a flag
// Steam legitimately set survives.
//
// Why the write is gated
// ----------------------
// `OwnershipFlags` sits at +0x1C of an object LumaCore does not own. A guessed
// offset that drifts is not a wrong pixel: bit 0 of an unrelated dword is a
// corrupted client. The earlier attempt in this codebase cleared the whole
// dword at that offset and Steam later dereferenced a torn entry (virtual call
// with this==NULL inside its own job dispatch). So the write now needs three
// independent proofs, and a rejected sample is a layout move rather than a
// value to preserve: the caller skips the write and says so.
// ---------------------------------------------------------------------------
namespace SteamUI::policy {

// An ownership word outside this mask is not "a flag we do not know": it means
// the dword under our offset is no longer the ownership word, so the layout
// moved. The mask is the union of every bit Valve defines (see
// EAppOwnershipFlags); a genuinely new bit landing here is a real signal to
// re-derive the offset, not something to mask away silently.
inline constexpr std::uint32_t kOwnershipKnownMask = 0x003FFFFFu;

// Same reasoning for EAppState: the union of every bit this client defines,
// which runs up to k_EAppStateStopping (0x08000000). The mask is deliberately
// not narrower than that: a guard tight enough to reject a healthy "stopping"
// card would refuse the repair exactly when the user is restarting a game, and
// a fault is still caught, because a moved offset almost never lands on a
// dword whose bits all sit below bit 28.
inline constexpr std::uint32_t kAppStateKnownMask = 0x0FFFFFFFu;

// The appId is the low 24 bits of the 64-bit GameID; Steam never mints a
// larger app id, so a mismatch means we are not looking at the object this
// build was compiled against.
inline constexpr std::uint64_t kGameIdAppIdMask = 0x00FFFFFFull;

enum class OverviewVerdict {
    Ok,
    NullObject,
    AppIdZero,
    GameIdMismatch,
    OwnershipOutOfMask,
    StateOutOfMask,
};

inline const char* OverviewVerdictText(OverviewVerdict verdict) noexcept {
    switch (verdict) {
    case OverviewVerdict::Ok:
        return "ok";
    case OverviewVerdict::NullObject:
        return "null object";
    case OverviewVerdict::AppIdZero:
        return "appId is zero";
    case OverviewVerdict::GameIdMismatch:
        return "gameId and appId disagree (layout moved?)";
    case OverviewVerdict::OwnershipOutOfMask:
        return "ownership flags outside the known mask (layout moved?)";
    case OverviewVerdict::StateOutOfMask:
        return "app state outside the known mask (layout moved?)";
    }
    return "unknown";
}

// Does this object actually look like the CSteamApp we compiled against?
inline OverviewVerdict InspectAppOverview(const CSteamApp* app) noexcept {
    if (!app)
        return OverviewVerdict::NullObject;
    if (app->AppId == k_uAppIdInvalid)
        return OverviewVerdict::AppIdZero;
    if ((app->GameId & kGameIdAppIdMask) != static_cast<std::uint64_t>(app->AppId))
        return OverviewVerdict::GameIdMismatch;
    if ((static_cast<std::uint32_t>(app->OwnershipFlags) & ~kOwnershipKnownMask) != 0)
        return OverviewVerdict::OwnershipOutOfMask;
    if ((static_cast<std::uint32_t>(app->AppStateFlags) & ~kAppStateKnownMask) != 0)
        return OverviewVerdict::StateOutOfMask;
    return OverviewVerdict::Ok;
}

// Evidence that these offsets are the live object: one matching app could be a
// coincidence, two different apps matching the same layout cannot. The fill
// hook runs for every card on every snapshot, so the latch costs nothing and
// removes the single-sample risk entirely.
struct ProbeState {
    std::uint32_t samples = 0;
    AppId_t firstAppId = k_uAppIdInvalid;
    bool latched = false;
};

// Returns true on the sample that latches the probe.
inline bool RecordProbeSample(ProbeState& state, const CSteamApp& app) noexcept {
    if (state.latched)
        return false;
    if (InspectAppOverview(&app) != OverviewVerdict::Ok) {
        state.samples = 0;
        state.firstAppId = k_uAppIdInvalid;
        return false;
    }
    if (state.firstAppId == k_uAppIdInvalid) {
        state.firstAppId = app.AppId;
        state.samples = 1;
        return false;
    }
    if (app.AppId != state.firstAppId) {
        state.latched = true;
        ++state.samples;
        return true;
    }
    ++state.samples;
    return false;
}

enum class OwnershipAction {
    None,
    Stamp,
    Clear,
};

struct OwnershipDecision {
    OwnershipAction action = OwnershipAction::None;
    const char* reason = "";
};

// Everything the decision needs, in one place, so the call site cannot forget
// one condition.
//
// `managed` is LuaLoader::HasDepot(appId): the app is configured by a script
// AND not genuinely provided by Steam.
//
// `steamProvided` is LuaLoader::IsSteamProvidedApp(appId): Steam backs this app
// with a real licence, a real purchase or a real family share. It is normally
// already folded into `managed`, which is why it is a separate gate rather than
// a comment: the two reads come from two loads of the same atomic policy
// snapshot, and a reload landing between them is exactly the moment a purchased
// app could otherwise be treated as managed. Both are read from that snapshot
// and not from the mutable sets behind it, so this stays safe to call from the
// fill path, which runs for every card of every snapshot.
//
// `sampleOk` is this card's InspectAppOverview verdict: a rejected card is
// never written even if the probe latched earlier on other apps.
struct WriteInputs {
    bool managed = false;
    bool steamProvided = false;
    bool explicitRemoval = false;
    bool sampleOk = false;
    bool probeLatched = false;
    std::uint32_t currentFlags = 0;
};

inline OwnershipDecision DecideOwnershipWrite(const WriteInputs& in) noexcept {
    // Layout evidence first: without it, the offset itself is a guess.
    if (!in.sampleOk)
        return {OwnershipAction::None, "sample-rejected"};
    if (!in.probeLatched)
        return {OwnershipAction::None, "probe-unproven"};

    if (in.managed) {
        // A licence Steam granted is not ours to rewrite, and a real family share
        // is displayed through Steam's own answer. This is the case the old
        // unconditional clear got wrong: it stripped a purchased app's bit.
        if (in.steamProvided)
            return {OwnershipAction::None, "steam-provided"};

        const bool owned = (in.currentFlags & static_cast<std::uint32_t>(k_EAppOwnershipFlags_Owned)) != 0;
        if (owned)
            return {OwnershipAction::None, "already-owned"};
        return {OwnershipAction::Stamp, "owned"};
    }

    if (!in.explicitRemoval)
        return {OwnershipAction::None, "not-managed"};
    if (in.steamProvided)
        return {OwnershipAction::None, "steam-provided"};

    const bool owned = (in.currentFlags & static_cast<std::uint32_t>(k_EAppOwnershipFlags_Owned)) != 0;
    if (!owned)
        return {OwnershipAction::None, "already-clear"};
    return {OwnershipAction::Clear, "explicit-removal"};
}

// Set the owned bit, leave every other flag exactly as the client wrote it.
// Deliberately additive: a Clear would have to know what the dword held before
// LumaCore touched it, and that knowledge does not survive a fill.
inline std::uint32_t ApplyOwned(std::uint32_t flags) noexcept {
    return flags | static_cast<std::uint32_t>(k_EAppOwnershipFlags_Owned);
}

// The reverse, used only on the removal path where LumaCore itself put the bit
// there. Same additive discipline: one bit, nothing else.
inline std::uint32_t ApplyCleared(std::uint32_t flags) noexcept {
    return flags & ~static_cast<std::uint32_t>(k_EAppOwnershipFlags_Owned);
}

} // namespace SteamUI::policy
