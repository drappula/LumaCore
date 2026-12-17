// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

// Unit suite for config/AcfPolicy.h.
//
// Every row this parser returns becomes a manifest pin, so the cases that
// matter are the ones where the file cannot be trusted: a write cut short
// mid-section, a file that belongs to another app, and a placeholder manifest
// id. In each case the answer must be "no rows", never "the rows read so far".

#include "config/AcfPolicy.h"

#include <cstdio>
#include <string>

namespace acf = LumaCore::acf;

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

// A realistic appmanifest: other top-level sections before and after the depot
// table, tab indentation, and the trailing `}` the real file always carries.
const char* kAcf =
    "\"AppState\"\n"
    "{\n"
    "\t\"appid\"\t\t\"3764200\"\n"
    "\t\"Universe\"\t\t\"1\"\n"
    "\t\"name\"\t\t\"Test Game\"\n"
    "\t\"StateFlags\"\t\t\"4\"\n"
    "\t\"installdir\"\t\t\"TestGame\"\n"
    "\t\"InstalledDepots\"\n"
    "\t{\n"
    "\t\t\"3764201\"\n"
    "\t\t{\n"
    "\t\t\t\"manifest\"\t\t\"1234567890123456789\"\n"
    "\t\t\t\"size\"\t\t\"12345\"\n"
    "\t\t}\n"
    "\t\t\"3764202\"\n"
    "\t\t{\n"
    "\t\t\t\"manifest\"\t\t\"987654321098765432\"\n"
    "\t\t\t\"size\"\t\t\"6789\"\n"
    "\t\t}\n"
    "\t}\n"
    "\t\"UserConfig\"\n"
    "\t{\n"
    "\t\t\"language\"\t\t\"english\"\n"
    "\t}\n"
    "}\n";

void TestWholeFile() {
    const auto parsed = acf::ParseInstalledDepots(kAcf, 3764200);
    Check(parsed.verdict == acf::Verdict::Ok, "a whole file parses");
    CheckEq(parsed.rows.size(), std::size_t{2}, "two depot rows");
    CheckEq(parsed.rows.at(3764201), std::uint64_t{1234567890123456789ull}, "first gid");
    CheckEq(parsed.rows.at(3764202), std::uint64_t{987654321098765432ull}, "second gid");

    // Passing 0 skips the appid cross-check, for a caller that already matched
    // on a filename it controls.
    Check(acf::ParseInstalledDepots(kAcf, 0).verdict == acf::Verdict::Ok,
          "appid check can be skipped");
}

void TestWrongApp() {
    const auto parsed = acf::ParseInstalledDepots(kAcf, 730);
    Check(parsed.verdict == acf::Verdict::WrongApp, "another app's file is refused");
    Check(parsed.rows.empty(), "a refused file yields no rows");
}

void TestTruncated() {
    // Cut the file mid-section, the way an interrupted write leaves it: the
    // depot table opens and never closes.
    std::string cut(kAcf);
    const std::size_t at = cut.find("\t\"UserConfig\"");
    Check(at != std::string::npos, "fixture has a section after the depots");
    cut.erase(at);

    const auto parsed = acf::ParseInstalledDepots(cut, 3764200);
    Check(parsed.verdict == acf::Verdict::Truncated, "a cut file is refused");
    Check(parsed.rows.empty(), "a cut file yields no rows");

    // A row that was readable before the cut must not survive either: a partial
    // pin set reads as missing content and produces a fake update.
    Check(cut.find("1234567890123456789") != std::string::npos,
          "fixture still contains the readable row");
}

void TestPlaceholderGids() {
    std::string text(kAcf);
    // Steam writes the nil sentinel as a placeholder; it is never a real
    // manifest, so pinning to it can only create a fake update.
    const std::size_t at = text.find("1234567890123456789");
    text.replace(at, 19, "18446744073709551615");

    const auto parsed = acf::ParseInstalledDepots(text, 3764200);
    Check(parsed.verdict == acf::Verdict::Ok, "the other row still parses");
    CheckEq(parsed.rows.size(), std::size_t{1}, "the placeholder row is dropped");
    Check(parsed.rows.find(3764201) == parsed.rows.end(), "nil gid never becomes a pin");

    // A zero gid is the same class of placeholder.
    std::string zero(kAcf);
    const std::size_t zat = zero.find("987654321098765432");
    zero.replace(zat, 18, "000000000000000000");
    const auto zeroParsed = acf::ParseInstalledDepots(zero, 3764200);
    CheckEq(zeroParsed.rows.size(), std::size_t{1}, "a zero gid is dropped");
}

void TestEmptyAndLegacy() {
    Check(acf::ParseInstalledDepots("", 1).verdict == acf::Verdict::Empty, "empty text is empty");
    Check(acf::ParseInstalledDepots("\"AppState\"\n{\n}\n", 1).verdict == acf::Verdict::Empty,
          "a file with no depot table is empty");

    // Older appmanifests spell the section "Depots".
    const char* legacy =
        "\"AppState\"\n"
        "{\n"
        "\t\"appid\"\t\t\"440\"\n"
        "\t\"Depots\"\n"
        "\t{\n"
        "\t\t\"441\"\n"
        "\t\t{\n"
        "\t\t\t\"manifest\"\t\t\"5555555555555555555\"\n"
        "\t\t}\n"
        "\t}\n"
        "}\n";
    const auto parsed = acf::ParseInstalledDepots(legacy, 440);
    Check(parsed.verdict == acf::Verdict::Ok, "the legacy section name parses");
    CheckEq(parsed.rows.at(441), std::uint64_t{5555555555555555555ull}, "legacy gid");
}

void TestGidPlausibility() {
    Check(!acf::IsPlausibleGid(0), "zero is not a gid");
    Check(!acf::IsPlausibleGid(acf::kGidNil), "the nil sentinel is not a gid");
    Check(acf::IsPlausibleGid(1), "a small id is still a gid");
    Check(acf::IsPlausibleGid(acf::kGidNil - 1), "the id below nil is a gid");
}

} // namespace

int wmain() {
    TestWholeFile();
    TestWrongApp();
    TestTruncated();
    TestPlaceholderGids();
    TestEmptyAndLegacy();
    TestGidPlausibility();

    if (g_failures != 0) {
        std::printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("AcfPolicy: all checks passed\n");
    return 0;
}
