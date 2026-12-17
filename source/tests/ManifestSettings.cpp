// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "config/Settings.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc < 2) return 2;
        const auto root = std::filesystem::path(argv[1]) / (L"settings-" + std::to_wstring(GetCurrentProcessId()));
        std::filesystem::create_directories(root);
        const auto file = root / L"lumacore.toml";
        auto check = [](bool value, const char* message) { if (!value) throw std::runtime_error(message); };
        auto load = [&](const std::string& text) {
            { std::ofstream out(file); out << text; }
            Settings::Load(file.string());
            return Settings::ManifestConfig();
        };
        auto defaults = load("[dev]\ncef_debug_port = 0\n");
        check(!defaults->enabled && defaults->codeUrls.empty(), "new installation remains opt-in");
        auto legacy = load("[manifest_fetch]\narchive_enabled = true\narchive_url = 'https://example.test/{appid}/{depotid}/{gid}'\narchive_dir = 'cache-source'\nurls = []\n");
        check(legacy->enabled && legacy->sources == std::vector<std::string>{"custom"}, "legacy archive enabled");
        check(legacy->localSources.size() == 1 && legacy->steamRoot == root, "legacy directory is a source");
        check(legacy->archiveUrl == "https://example.test/{appid}/{depotid}/{gid}" && legacy->codeUrls.empty(), "legacy URL retained and empty code chain honored");
        auto modern = load("[manifest_fetch]\narchive_enabled = true\nurl = 'https://code.example/{gid}'\n[manifest_update]\nenabled = false\nsources = ['ryuu','hubcap']\npreseed_wait_ms = 999999\n");
        check(!modern->enabled && modern->sources == std::vector<std::string>{"ryuu", "hubcap"}, "new settings override legacy and preserve source order");
        check(modern->preseedWaitMs == 10000 && modern->codeUrls.size() == 1, "bounded values and separate custom code compatibility");
        check(legacy->enabled && legacy->sources.size() == 1, "configuration snapshots remain immutable");
        auto disabled = load("[manifest_fetch]\narchive_enabled = false\n");
        check(!disabled->enabled, "legacy disable retained");
        auto empty = load("[manifest_update]\nenabled = true\nsources = []\n");
        check(empty->sources.empty(), "local-only source list honored");
        std::filesystem::remove_all(root);
        std::cout << "Manifest configuration migration contracts passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
