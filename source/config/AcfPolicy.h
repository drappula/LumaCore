// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

#include "Steam/Types.h"

// appmanifest_<app>.acf — reading Steam's own record of what is installed.
//
// LumaCore turns these rows into implicit manifest pins so Steam stops
// demanding a network fetch before launch. That makes the file load-bearing:
// a row it should not trust becomes a pin, and a wrong pin is not a cosmetic
// error. Pinning a depot to a garbage manifest id makes Steam believe the
// installed content is stale, which is the fake update loop; taking rows from
// another app's file pins depots this app does not own.
//
// So the reader proves three things before returning any row:
//   * the file is whole (every brace it opened is closed) — a write interrupted
//     mid-section must not be read as "these are all the depots";
//   * the `appid` inside agrees with the app that asked (a renamed or
//     hand-copied file is ignored, not applied to the wrong game);
//   * each manifest id is a plausible gid — not 0, not Steam's nil sentinel.
//
// Pure and header-only: no file IO, no Windows, so the unit suite drives the
// real parser with literal file text.
namespace LumaCore::acf {

// Steam's nil gid. It appears in appmanifests as a placeholder and is never a
// manifest that exists, so pinning a depot to it can only produce a fake update.
inline constexpr std::uint64_t kGidNil = 0xFFFFFFFFFFFFFFFFull;

enum class Verdict {
    Ok,          // every row is safe to use
    Empty,       // the file opened but carries no depot rows
    Truncated,   // the depots section never closed: the file was cut short
    WrongApp,    // the `appid` inside names a different app
};

inline const char* VerdictText(Verdict verdict) noexcept {
    switch (verdict) {
    case Verdict::Ok:
        return "ok";
    case Verdict::Empty:
        return "no depot rows";
    case Verdict::Truncated:
        return "depots section never closed (truncated file?)";
    case Verdict::WrongApp:
        return "appid inside the file names another app";
    }
    return "unknown";
}

// A gid is plausible when it is a real manifest id: non-zero and not the nil
// sentinel. Both appear in hand-edited and partially-written appmanifests.
inline bool IsPlausibleGid(std::uint64_t gid) noexcept {
    return gid != 0 && gid != kGidNil;
}

struct ParsedDepots {
    std::unordered_map<std::uint64_t, std::uint64_t> rows; // depot id -> manifest gid
    Verdict verdict = Verdict::Empty;
};

namespace detail {

// Value of the first `"key"` occurrence, as an unsigned decimal. Returns false
// when the key is absent or its value is not a number.
inline bool FindQuotedUint(std::string_view text, std::string_view key, std::uint64_t& out) {
    std::string needle;
    needle.reserve(key.size() + 2);
    needle.push_back('"');
    needle.append(key);
    needle.push_back('"');

    const std::size_t at = text.find(needle);
    if (at == std::string_view::npos)
        return false;

    std::size_t i = at + needle.size();
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t'))
        ++i;
    if (i >= text.size() || text[i] != '"')
        return false;
    ++i;

    std::uint64_t value = 0;
    bool any = false;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
        const std::uint64_t digit = static_cast<std::uint64_t>(text[i] - '0');
        // A gid is 64-bit; a longer digit run is malformed, and letting it wrap
        // could land on a value that looks plausible and becomes a pin.
        if (value > (UINT64_MAX - digit) / 10)
            return false;
        value = value * 10 + digit;
        any = true;
        ++i;
    }
    if (!any || i >= text.size() || text[i] != '"')
        return false;
    out = value;
    return true;
}

// Index of the first `"key"` occurrence, or npos.
inline std::size_t FindKey(std::string_view text, std::string_view key) {
    std::string needle;
    needle.reserve(key.size() + 2);
    needle.push_back('"');
    needle.append(key);
    needle.push_back('"');
    return text.find(needle);
}

// Quoted token starting at `at` (which must point at the opening quote).
inline bool QuotedToken(std::string_view text, std::size_t at, std::string_view& out) {
    if (at >= text.size() || text[at] != '"')
        return false;
    const std::size_t end = text.find('"', at + 1);
    if (end == std::string_view::npos)
        return false;
    out = text.substr(at + 1, end - at - 1);
    return true;
}

inline bool ParseUint(std::string_view token, std::uint64_t& out) {
    if (token.empty())
        return false;
    std::uint64_t value = 0;
    for (const char c : token) {
        if (c < '0' || c > '9')
            return false;
        const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
        if (value > (UINT64_MAX - digit) / 10)
            return false;
        value = value * 10 + digit;
    }
    out = value;
    return true;
}

// A complete appmanifest opens and closes the same number of braces. A file
// that ends mid-block is what an interrupted write leaves behind, and every
// section after the cut is simply absent — which reads as "not installed"
// rather than "not known", the exact confusion that produces a fake update.
inline bool BracesBalanced(std::string_view text) {
    int depth = 0;
    for (const char c : text) {
        if (c == '{') {
            ++depth;
        } else if (c == '}') {
            --depth;
            if (depth < 0)
                return false;
        }
    }
    return depth == 0;
}

} // namespace detail

// Parse the depot table out of an appmanifest.
//
// `expectedAppId` is the app whose file this is supposed to be; pass 0 to skip
// the cross-check (used by tests and by callers that already matched on a
// filename they control).
inline ParsedDepots ParseInstalledDepots(std::string_view text, AppId_t expectedAppId) {
    ParsedDepots out;

    if (expectedAppId != 0) {
        std::uint64_t declared = 0;
        if (detail::FindQuotedUint(text, "appid", declared) &&
            declared != static_cast<std::uint64_t>(expectedAppId)) {
            out.verdict = Verdict::WrongApp;
            return out;
        }
    }

    // The whole file has to be whole, not just the section we read: a cut after
    // the depot table still means the file is not the record Steam wrote.
    if (!detail::BracesBalanced(text)) {
        out.verdict = Verdict::Truncated;
        return out;
    }

    // Both spellings occur: modern Steam writes "InstalledDepots", older
    // appmanifests write "Depots". Prefer the former when both exist.
    std::size_t section = detail::FindKey(text, "InstalledDepots");
    if (section == std::string_view::npos)
        section = detail::FindKey(text, "Depots");
    if (section == std::string_view::npos) {
        out.verdict = Verdict::Empty;
        return out;
    }

    // Walk from the section key. `depth` is relative to the section: 0 before
    // its opening brace, 1 inside the depot table, 2 inside one depot block.
    int depth = 0;
    bool opened = false;
    bool closed = false;
    std::uint64_t currentDepot = 0;
    std::size_t lineStart = section;

    while (lineStart < text.size()) {
        std::size_t lineEnd = text.find('\n', lineStart);
        if (lineEnd == std::string_view::npos)
            lineEnd = text.size();
        const std::string_view line = text.substr(lineStart, lineEnd - lineStart);
        const std::size_t next = lineEnd + 1;

        for (const char c : line) {
            if (c == '{') {
                ++depth;
                if (depth == 1) opened = true;
            } else if (c == '}') {
                --depth;
                if (opened && depth == 0) {
                    closed = true;
                    break;
                }
            }
        }

        if (closed)
            break;
        if (depth < 0) { // a brace we never opened: treat as a broken file
            out.rows.clear();
            out.verdict = Verdict::Truncated;
            return out;
        }

        if (opened) {
            // A depot id line: a bare quoted number at depth 1 with no brace on
            // the same line (the block itself opens on the following line).
            if (depth == 1 && line.find('{') == std::string_view::npos) {
                const std::size_t q = line.find('"');
                std::string_view token;
                if (q != std::string_view::npos && detail::QuotedToken(line, q, token)) {
                    std::uint64_t id = 0;
                    if (detail::ParseUint(token, id) && id != 0)
                        currentDepot = id;
                }
            } else if (depth == 2 && currentDepot != 0) {
                const std::size_t k = line.find("\"manifest\"");
                if (k != std::string_view::npos) {
                    const std::size_t q = line.find('"', k + 10);
                    std::string_view token;
                    std::uint64_t gid = 0;
                    if (q != std::string_view::npos && detail::QuotedToken(line, q, token) &&
                        detail::ParseUint(token, gid) && IsPlausibleGid(gid)) {
                        out.rows[currentDepot] = gid;
                    }
                }
            }
        }

        lineStart = next;
    }

    if (!opened) {
        out.verdict = Verdict::Empty;
        return out;
    }
    if (!closed) {
        // Cut short: the rows collected so far are not "all the depots", so
        // using them would pin a partial set and read as missing content.
        out.rows.clear();
        out.verdict = Verdict::Truncated;
        return out;
    }

    out.verdict = out.rows.empty() ? Verdict::Empty : Verdict::Ok;
    return out;
}

} // namespace LumaCore::acf
