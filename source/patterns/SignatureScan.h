// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

// Pure signature scan over a byte range.
//
// The reason this is its own unit rather than a loop inside ByteScan.cpp: a
// scan that returns the FIRST hit cannot tell "the function is here" from "the
// function is here, and a duplicated stub or a mid-block fragment also looks
// like it". Hooking the wrong one is not a visible error — it is a detour on an
// address Steam never calls, or one it calls with a different frame, which
// shows up much later as a crash with no LumaCore frame on the stack.
//
// So the scan reports Ambiguous instead of guessing, and the caller refuses the
// hook. A skipped hook is a degraded feature that logs; a wrong hook is a
// corrupted client.
namespace LumaCore::pattern {

enum class ScanStatus {
    Unique,   // exactly one match: safe to hook
    NotFound, // no match: the build does not carry this code
    Ambiguous,// two or more matches: refuse, the signature needs tightening
    Invalid,  // malformed input (empty pattern, mask/byte length disagree)
};

struct ScanResult {
    ScanStatus status = ScanStatus::NotFound;
    std::size_t offset = 0;      // first match, only meaningful for Unique
    std::size_t secondOffset = 0;// second match, only meaningful for Ambiguous
};

// `mask[i] != 0` means "byte i must equal bytes[i]"; 0 is a wildcard.
//
// The first concrete byte is the memchr anchor: a byte-at-a-time walk over a
// 26 MB module is far slower than letting memchr skip the stretches that cannot
// start a match, and this runs during hook install.
//
// Stops at the second match: the caller only needs to know that a second one
// exists, and a one-byte pattern over a 26 MB image would otherwise walk the
// whole thing to count matches nobody reads.
inline ScanResult FindUniqueSignatureMatch(const std::uint8_t* haystack, std::size_t haystackLen,
                                           const std::vector<std::uint8_t>& bytes,
                                           const std::vector<std::uint8_t>& mask) {
    if (!haystack || bytes.empty() || mask.size() != bytes.size())
        return {ScanStatus::Invalid, 0, 0};

    const std::size_t patLen = bytes.size();
    if (haystackLen < patLen)
        return {ScanStatus::NotFound, 0, 0};

    // Anchor on the first byte the mask pins down. An all-wildcard pattern has
    // nothing to anchor on and nothing to prove: it matches everywhere.
    std::size_t anchorOff = SIZE_MAX;
    std::uint8_t anchorByte = 0;
    for (std::size_t k = 0; k < patLen; ++k) {
        if (mask[k]) {
            anchorOff = k;
            anchorByte = bytes[k];
            break;
        }
    }
    if (anchorOff == SIZE_MAX)
        return {ScanStatus::Invalid, 0, 0};

    const std::size_t lastStart = haystackLen - patLen;
    const std::uint8_t* scanFrom = haystack + anchorOff;
    std::size_t left = lastStart + 1;

    bool found = false;
    std::size_t first = 0;

    while (left) {
        const auto* hit = static_cast<const std::uint8_t*>(std::memchr(scanFrom, anchorByte, left));
        if (!hit)
            break;

        const std::size_t start = static_cast<std::size_t>(hit - anchorOff - haystack);
        bool matched = true;
        for (std::size_t j = 0; j < patLen; ++j) {
            if (mask[j] && haystack[start + j] != bytes[j]) {
                matched = false;
                break;
            }
        }
        if (matched) {
            if (found)
                return {ScanStatus::Ambiguous, first, start};
            found = true;
            first = start;
        }

        const std::size_t consumed = static_cast<std::size_t>(hit + 1 - scanFrom);
        if (consumed >= left)
            break;
        left -= consumed;
        scanFrom = hit + 1;
    }

    if (!found)
        return {ScanStatus::NotFound, 0, 0};
    return {ScanStatus::Unique, first, 0};
}

inline const char* ScanStatusText(ScanStatus status) noexcept {
    switch (status) {
    case ScanStatus::Unique:
        return "unique";
    case ScanStatus::NotFound:
        return "not-found";
    case ScanStatus::Ambiguous:
        return "ambiguous";
    case ScanStatus::Invalid:
        return "invalid";
    }
    return "unknown";
}

} // namespace LumaCore::pattern
