// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "config/LuaLoader.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <windows.h>

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc < 2) return 2;
        const auto root = std::filesystem::path(argv[1]) / (L"lua-policy-" + std::to_wstring(GetCurrentProcessId()));
        std::filesystem::create_directories(root);
        const auto game = root / L"654320.lua";
        const auto overridePath = root / L"00_LetUpdate_override.lua";
        { std::ofstream out(game); out << "addappid(654320)\naddappid(654321)\nsetManifestid(654321,\"18446744073709551614\")\n"; }
        auto check = [](bool value, const char* what) { if (!value) throw std::runtime_error(what); };
        LuaLoader::ParseDirectory(root.string());
        auto policy = LuaLoader::GetManifestPolicy();
        check(policy->Eligible(654320, 654321), "loaded membership");
        check(policy->pins.at(654321).gid == 18446744073709551614ull, "explicit uint64 pin");
        { std::ofstream out(overridePath); out << "skipmanifestpin(654321)\n"; }
        LuaLoader::ParseFile(overridePath.string());
        check(!LuaLoader::GetManifestPolicy()->pins.contains(654321), "skip clears existing explicit pin");
        LuaLoader::ParseFile(game.string());
        check(!LuaLoader::GetManifestPolicy()->pins.contains(654321), "game reload cannot restore excluded pin");
        LuaLoader::MarkOwned(654320);
        LuaLoader::ReloadDirectories({root.string()});
        check(!LuaLoader::GetManifestPolicy()->Eligible(654320, 654321), "reload retains real ownership");
        LuaLoader::MarkNotSteamProvided(654320);
        check(LuaLoader::GetManifestPolicy()->Eligible(654320, 654321), "genuine entitlement revocation reclassifies");
        std::filesystem::remove(overridePath);
        LuaLoader::ReloadDirectories({root.string()});
        check(LuaLoader::GetManifestPolicy()->pins.at(654321).gid == 18446744073709551614ull, "disable updates restores explicit version");
        std::filesystem::remove(game);
        LuaLoader::UnloadFile(game.string());
        check(!LuaLoader::GetManifestPolicy()->Eligible(654320, 654321), "removed game leaves acquisition scope");
        std::filesystem::remove_all(root);
        std::cout << "Lua pin and ownership reload contracts passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
