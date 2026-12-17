// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

// Unit suite for patterns/SignatureScan.h.
//
// The scan decides whether a hook installs at all, so the cases that matter are
// the ones where the old "first hit wins" rule was wrong: a duplicated stub, an
// overlapping repeat, and a leading wildcard (where anchoring on byte 0 instead
// of the first concrete byte shifts every reported offset).

#include "patterns/SignatureScan.h"

#include <cstdio>
#include <cstdint>
#include <vector>

namespace p = LumaCore::pattern;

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

// "48 8B 05 ?? ?? ?? ?? C3" — a plausible prologue with a wildcard tail.
std::vector<std::uint8_t> Bytes(std::initializer_list<int> values) {
    std::vector<std::uint8_t> out;
    for (int v : values) out.push_back(static_cast<std::uint8_t>(v));
    return out;
}

std::vector<std::uint8_t> Mask(const char* spec) {
    std::vector<std::uint8_t> out;
    for (const char* s = spec; *s; ++s) out.push_back(*s == 'x' ? 1 : 0);
    return out;
}

// ── baseline ──────────────────────────────────────────────────────────────
void TestUniqueAndMissing() {
    const std::vector<std::uint8_t> hay = Bytes({0x00, 0x48, 0x8B, 0x05, 0xAA, 0xBB, 0xC3, 0x00});
    const auto bytes = Bytes({0x48, 0x8B, 0x05, 0xAA, 0xBB, 0xC3});
    const auto mask = Mask("xxxxxx");

    const auto unique = p::FindUniqueSignatureMatch(hay.data(), hay.size(), bytes, mask);
    Check(unique.status == p::ScanStatus::Unique, "single match is unique");
    CheckEq(unique.offset, std::size_t{1}, "single match reports its offset");

    const auto absent = Bytes({0x48, 0x8B, 0x05, 0xAA, 0xBB, 0xC4});
    Check(p::FindUniqueSignatureMatch(hay.data(), hay.size(), absent, mask).status ==
              p::ScanStatus::NotFound,
          "absent pattern is not found");

    // Haystack shorter than the pattern: no scan, no read past the end.
    Check(p::FindUniqueSignatureMatch(hay.data(), 3, bytes, mask).status == p::ScanStatus::NotFound,
          "short haystack is not found");
}

// ── the fix: a second match is a refusal, not a coin flip ────────────────
void TestAmbiguous() {
    // The same prologue emitted twice, as a duplicated thunk would be.
    const std::vector<std::uint8_t> hay =
        Bytes({0x48, 0x8B, 0x05, 0x11, 0x22, 0xC3, 0x90, 0x48, 0x8B, 0x05, 0x33, 0x44, 0xC3});
    const auto bytes = Bytes({0x48, 0x8B, 0x05});
    const auto mask = Mask("xxx");

    const auto result = p::FindUniqueSignatureMatch(hay.data(), hay.size(), bytes, mask);
    Check(result.status == p::ScanStatus::Ambiguous, "two matches are ambiguous");
    CheckEq(result.offset, std::size_t{0}, "ambiguous reports the first offset");
    CheckEq(result.secondOffset, std::size_t{7}, "ambiguous reports the second offset");

    // Overlapping repeats count as separate matches too: "AA AA" appears at 0
    // and at 1 in "AA AA AA", and a hook on either is a guess.
    const std::vector<std::uint8_t> run = Bytes({0xAA, 0xAA, 0xAA});
    const auto two = Bytes({0xAA, 0xAA});
    Check(p::FindUniqueSignatureMatch(run.data(), run.size(), two, Mask("xx")).status ==
              p::ScanStatus::Ambiguous,
          "overlapping repeats are ambiguous");
}

// ── wildcards ─────────────────────────────────────────────────────────────
void TestWildcards() {
    const std::vector<std::uint8_t> hay = Bytes({0x00, 0x48, 0x8B, 0x05, 0xDE, 0xAD, 0xC3, 0x00});

    // A wildcard position may hold anything.
    const auto wild = Bytes({0x48, 0x8B, 0x05, 0x00, 0x00, 0xC3});
    const auto wildMask = Mask("xxx??x");
    Check(p::FindUniqueSignatureMatch(hay.data(), hay.size(), wild, wildMask).status ==
              p::ScanStatus::Unique,
          "wildcards match any byte");

    // A leading wildcard is the anchoring trap: the anchor is byte 2, not byte
    // 0, so the reported offset must still be the match start.
    const std::vector<std::uint8_t> lead = Bytes({0x00, 0x48, 0x8B, 0x05, 0xC3, 0x00});
    const auto leadBytes = Bytes({0x00, 0x48, 0x8B, 0x05});
    const auto leadMask = Mask("?xxx");
    const auto leadResult = p::FindUniqueSignatureMatch(lead.data(), lead.size(), leadBytes, leadMask);
    Check(leadResult.status == p::ScanStatus::Unique, "leading wildcard matches");
    CheckEq(leadResult.offset, std::size_t{0}, "leading wildcard reports the match start");

    // A match flush against the end of the buffer.
    const auto tailBytes = Bytes({0x8B, 0x05});
    const auto tailResult = p::FindUniqueSignatureMatch(lead.data(), lead.size(), tailBytes, Mask("xx"));
    Check(tailResult.status == p::ScanStatus::Unique, "match at the buffer end");
    CheckEq(tailResult.offset, std::size_t{2}, "match at the buffer end reports its offset");
}

// ── malformed input never scans ───────────────────────────────────────────
void TestInvalid() {
    const std::vector<std::uint8_t> hay = Bytes({0x01, 0x02, 0x03});

    Check(p::FindUniqueSignatureMatch(hay.data(), hay.size(), {}, Mask("")) .status ==
              p::ScanStatus::Invalid,
          "empty pattern is invalid");

    const auto bytes = Bytes({0x01, 0x02});
    Check(p::FindUniqueSignatureMatch(hay.data(), hay.size(), bytes, Mask("x")).status ==
              p::ScanStatus::Invalid,
          "mask/byte length mismatch is invalid");

    // An all-wildcard pattern matches at every offset; it proves nothing.
    Check(p::FindUniqueSignatureMatch(hay.data(), hay.size(), bytes, Mask("??")).status ==
              p::ScanStatus::Invalid,
          "all-wildcard pattern is invalid");

    Check(p::FindUniqueSignatureMatch(nullptr, 0, bytes, Mask("xx")).status ==
              p::ScanStatus::Invalid,
          "null haystack is invalid");
}

} // namespace

int wmain() {
    TestUniqueAndMissing();
    TestAmbiguous();
    TestWildcards();
    TestInvalid();

    if (g_failures != 0) {
        std::printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("SignatureScan: all checks passed\n");
    return 0;
}
