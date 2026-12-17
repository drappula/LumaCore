// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

// Unit suite for hooks/ui/AppOverviewPolicy.h.
//
// The header is pure: no logger, no globals, no Windows calls, so the tests
// drive the exact code the fill hook runs. Every case below is a decision the
// hook makes against a live Steam object, replayed against a synthetic one.
//
// The failure that matters most is the one that used to crash the client: a
// write into the ownership dword without proof that the offset is live. That is
// why "no evidence -> no write" is asserted from several directions, not once.

#include "hooks/ui/AppOverviewPolicy.h"

#include <cstdio>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace p = SteamUI::policy;

namespace {

int g_failures = 0;

void Check(bool value, const char* what) {
    if (!value) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}

template <typename A, typename B>
void CheckEq(const A& actual, const B& expected, const char* what) {
    if (!(actual == expected)) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}

// A synthetic CSteamApp that passes every guard. `gameId` is built the way
// Steam builds it: app id in the low 24 bits.
CSteamApp MakeApp(AppId_t appId, std::uint32_t flags = 0, std::uint32_t state = 0) {
    CSteamApp app{};
    app.vfptr = nullptr;
    app.GameId = 0x100000000ull | static_cast<std::uint64_t>(appId);
    app.AppId = appId;
    app.ReleaseState = EAppReleaseState::Released;
    app.OwnershipFlags = static_cast<EAppOwnershipFlags>(flags);
    app.AppStateFlags = static_cast<EAppState>(state);
    return app;
}

p::WriteInputs InputsFor(const CSteamApp& app) {
    p::WriteInputs in;
    in.currentFlags = static_cast<std::uint32_t>(app.OwnershipFlags);
    return in;
}

// ── InspectAppOverview ────────────────────────────────────────────────────
void TestInspect() {
    Check(p::InspectAppOverview(nullptr) == p::OverviewVerdict::NullObject, "null object rejected");

    CSteamApp app = MakeApp(440);
    Check(p::InspectAppOverview(&app) == p::OverviewVerdict::Ok, "well-formed object accepted");

    CSteamApp zero = MakeApp(440);
    zero.AppId = 0;
    Check(p::InspectAppOverview(&zero) == p::OverviewVerdict::AppIdZero, "zero appId rejected");

    // A drifted layout shows up as the gameId no longer naming the app.
    CSteamApp moved = MakeApp(440);
    moved.GameId = 0x100000000ull | 730ull;
    Check(p::InspectAppOverview(&moved) == p::OverviewVerdict::GameIdMismatch, "gameId mismatch rejected");

    // One bit above the highest defined ownership flag means this dword is not
    // the ownership word any more.
    CSteamApp badFlags = MakeApp(440, 0x00400000u);
    Check(p::InspectAppOverview(&badFlags) == p::OverviewVerdict::OwnershipOutOfMask,
          "ownership bit above the known mask rejected");

    CSteamApp badState = MakeApp(440, 0, 0x10000000u);
    Check(p::InspectAppOverview(&badState) == p::OverviewVerdict::StateOutOfMask,
          "app state bit above the known mask rejected");

    // Every flag Valve defines must pass the mask, or the guard would refuse a
    // perfectly healthy object. k_EAppStateStopping is the highest state bit
    // this client defines, and the one a too-tight mask gets wrong.
    CSteamApp allFlags = MakeApp(440, p::kOwnershipKnownMask, p::kAppStateKnownMask);
    Check(p::InspectAppOverview(&allFlags) == p::OverviewVerdict::Ok, "full known mask accepted");

    CSteamApp stopping = MakeApp(440, 0, static_cast<std::uint32_t>(k_EAppStateStopping));
    Check(p::InspectAppOverview(&stopping) == p::OverviewVerdict::Ok, "a stopping card is still a valid object");
}

// ── RecordProbeSample ─────────────────────────────────────────────────────
void TestProbe() {
    p::ProbeState probe;

    CSteamApp first = MakeApp(440);
    Check(!p::RecordProbeSample(probe, first), "one sample does not latch");

    // The same app again is still one app: a single object could be a
    // coincidence, so it cannot be the proof.
    CSteamApp same = MakeApp(440);
    Check(!p::RecordProbeSample(probe, same), "repeated app does not latch");
    Check(!probe.latched, "probe unlatched after repeats");

    CSteamApp second = MakeApp(730);
    Check(p::RecordProbeSample(probe, second), "second distinct app latches");
    Check(probe.latched, "probe latched");

    // Latched is terminal: later samples are not re-evaluated.
    CSteamApp third = MakeApp(570);
    Check(!p::RecordProbeSample(probe, third), "latched probe ignores further samples");

    // A rejected sample resets the count, so a run of good samples cannot be
    // stitched together across a layout fault.
    p::ProbeState reset;
    CSteamApp good = MakeApp(440);
    p::RecordProbeSample(reset, good);
    CSteamApp broken = MakeApp(440);
    broken.GameId = 0;
    Check(!p::RecordProbeSample(reset, broken), "rejected sample does not latch");
    Check(reset.samples == 0, "rejected sample resets the count");
    Check(reset.firstAppId == k_uAppIdInvalid, "rejected sample clears the first app");
}

// ── DecideOwnershipWrite ──────────────────────────────────────────────────
void TestDecide() {
    CSteamApp app = MakeApp(440);
    p::WriteInputs in = InputsFor(app);
    in.managed = true;

    // Evidence gates, in the order the policy checks them.
    in.sampleOk = false;
    in.probeLatched = true;
    Check(p::DecideOwnershipWrite(in).action == p::OwnershipAction::None, "rejected sample blocks the write");

    in.sampleOk = true;
    in.probeLatched = false;
    Check(p::DecideOwnershipWrite(in).action == p::OwnershipAction::None, "unproven probe blocks the write");

    in.probeLatched = true;
    Check(p::DecideOwnershipWrite(in).action == p::OwnershipAction::Stamp, "managed, unowned, proven -> stamp");

    // Not managed: a card LumaCore has no data for is Steam's to decide.
    in.managed = false;
    Check(p::DecideOwnershipWrite(in).action == p::OwnershipAction::None, "unmanaged card untouched");

    // A licence Steam granted is never rewritten. This is the case the old
    // unconditional clear got wrong. It also covers a real family share, which
    // is displayed through Steam's answer rather than a synthetic owned bit.
    in.managed = true;
    in.steamProvided = true;
    Check(p::DecideOwnershipWrite(in).action == p::OwnershipAction::None, "Steam-provided card preserved");
    in.steamProvided = false;

    // The bit the client already set is left alone (no pointless write churn).
    in.currentFlags = static_cast<std::uint32_t>(k_EAppOwnershipFlags_Owned);
    Check(p::DecideOwnershipWrite(in).action == p::OwnershipAction::None, "already-owned card untouched");

    // A different flag alone does not count as owned.
    in.currentFlags = static_cast<std::uint32_t>(k_EAppOwnershipFlags_Free);
    Check(p::DecideOwnershipWrite(in).action == p::OwnershipAction::Stamp, "non-owned flag still stamped");

    // Explicit removal of an unmanaged Lua app clears only the owned bit.
    in.managed = false;
    in.currentFlags = static_cast<std::uint32_t>(k_EAppOwnershipFlags_Owned);
    in.explicitRemoval = true;
    Check(p::DecideOwnershipWrite(in).action == p::OwnershipAction::Clear,
          "explicit removal of an owned unmanaged card clears it");

    in.currentFlags = static_cast<std::uint32_t>(k_EAppOwnershipFlags_Owned | k_EAppOwnershipFlags_Free);
    Check(p::DecideOwnershipWrite(in).action == p::OwnershipAction::Clear,
          "explicit removal clears the owned bit while other flags stay");

    in.currentFlags = static_cast<std::uint32_t>(k_EAppOwnershipFlags_Free);
    Check(p::DecideOwnershipWrite(in).action == p::OwnershipAction::None,
          "explicit removal of an unowned card does nothing");

    in.currentFlags = static_cast<std::uint32_t>(k_EAppOwnershipFlags_Owned);
    in.steamProvided = true;
    Check(p::DecideOwnershipWrite(in).action == p::OwnershipAction::None,
          "explicit removal never clears a Steam-provided card");
    in.steamProvided = false;

    in.explicitRemoval = false;
    Check(p::DecideOwnershipWrite(in).action == p::OwnershipAction::None,
          "unmanaged card without explicit removal untouched");
}

// ── ApplyOwned / ApplyCleared ─────────────────────────────────────────────
void TestApply() {
    const auto owned = static_cast<std::uint32_t>(k_EAppOwnershipFlags_Owned);
    const auto freeFlag = static_cast<std::uint32_t>(k_EAppOwnershipFlags_Free);

    CheckEq(p::ApplyOwned(0), owned, "stamp on a clear word sets bit 0");
    CheckEq(p::ApplyOwned(freeFlag), freeFlag | owned, "stamp preserves other flags");
    CheckEq(p::ApplyOwned(owned), owned, "stamp is idempotent");

    CheckEq(p::ApplyCleared(owned | freeFlag), freeFlag, "clear removes bit 0 only");
    CheckEq(p::ApplyCleared(freeFlag), freeFlag, "clear leaves a word without bit 0 alone");
    CheckEq(p::ApplyCleared(owned), 0u, "clear on owned-only word empties it");
}

// ── End to end: the sequence the fill hook runs ───────────────────────────
void TestFillSequence() {
    p::ProbeState probe;
    bool latched = false;

    auto fill = [&](CSteamApp& app, bool managed) {
        const auto verdict = p::InspectAppOverview(&app);
        if (verdict == p::OverviewVerdict::Ok && p::RecordProbeSample(probe, app))
            latched = true;

        p::WriteInputs in = InputsFor(app);
        in.managed = managed;
        in.sampleOk = verdict == p::OverviewVerdict::Ok;
        in.probeLatched = latched;
        if (p::DecideOwnershipWrite(in).action != p::OwnershipAction::Stamp)
            return false;
        app.OwnershipFlags = static_cast<EAppOwnershipFlags>(
            p::ApplyOwned(static_cast<std::uint32_t>(app.OwnershipFlags)));
        return true;
    };

    // First two cards only build evidence; the second one latches and, being
    // managed, is stamped in the same pass.
    CSteamApp a = MakeApp(440, 0);
    Check(!fill(a, true), "first card: no write before the probe latches");
    CSteamApp b = MakeApp(730, 0);
    Check(fill(b, true), "second card: latches and stamps");
    CheckEq(static_cast<std::uint32_t>(b.OwnershipFlags),
            static_cast<std::uint32_t>(k_EAppOwnershipFlags_Owned), "second card carries the owned bit");

    // Steam recomputes the flag on the next fill; the repair puts it back.
    b.OwnershipFlags = k_EAppOwnershipFlags_None;
    Check(fill(b, true), "re-stamped on the next fill");

    // An unmanaged card in the same library is left alone even with proof.
    CSteamApp c = MakeApp(570, 0);
    Check(!fill(c, false), "unmanaged card untouched after the probe latched");
    CheckEq(static_cast<std::uint32_t>(c.OwnershipFlags), 0u, "unmanaged card keeps Steam's value");

    // A genuinely owned card keeps every flag Steam set.
    CSteamApp d = MakeApp(400, static_cast<std::uint32_t>(k_EAppOwnershipFlags_Owned));
    p::WriteInputs in = InputsFor(d);
    in.managed = true;
    in.steamProvided = true;
    in.sampleOk = true;
    in.probeLatched = true;
    Check(p::DecideOwnershipWrite(in).action == p::OwnershipAction::None, "owned card not rewritten");

    // The fill sequence clears the owned bit for an explicitly removed card.
    CSteamApp e = MakeApp(12120, static_cast<std::uint32_t>(k_EAppOwnershipFlags_Owned));
    p::WriteInputs clearIn = InputsFor(e);
    clearIn.managed = false;
    clearIn.explicitRemoval = true;
    clearIn.sampleOk = true;
    clearIn.probeLatched = true;
    Check(p::DecideOwnershipWrite(clearIn).action == p::OwnershipAction::Clear,
          "explicitly removed card reaches clear");
}

} // namespace

int wmain() {
    TestInspect();
    TestProbe();
    TestDecide();
    TestApply();
    TestFillSequence();

    if (g_failures != 0) {
        std::printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("AppOverviewPolicy: all checks passed\n");
    return 0;
}
