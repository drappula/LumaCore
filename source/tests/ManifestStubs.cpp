// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "config/Settings.h"
#include "config/LuaLoader.h"
#include "runtime/HookStatus.h"
#include "runtime/ManifestRetry.h"
namespace ManifestRetry {
    void Prepare(const std::filesystem::path&) {}
    void Published(const ManifestUpdate::Request&) {}
    void Observed(const ManifestUpdate::Request&, int32_t) {}
    void Tick(const std::filesystem::path&, bool, int) {}
    void Stop(const std::filesystem::path&) {}
}
namespace Settings {
    std::shared_ptr<const ManifestUpdate::Config> ManifestConfig() { return std::make_shared<const ManifestUpdate::Config>(); }
    ReloadResult ReloadIfChanged() { return {}; }
}
namespace LuaLoader {
    std::shared_ptr<const ManifestPolicy> GetManifestPolicy() { return std::make_shared<const ManifestPolicy>(); }
    bool HasManifestCodeFunc() { return false; }
    bool HasManifestCodeFuncEx() { return false; }
    uint64_t CallManifestFetchCode(uint64_t) { return 0; }
    uint64_t CallManifestFetchCodeEx(AppId_t, AppId_t, uint64_t) { return 0; }
}
namespace HookStatus {
    void RecordManifestAcquisition(uint32_t, uint32_t, uint64_t, std::string, std::string, std::string, int64_t) {}
    void RecordManifestHook(bool, uint32_t, uint32_t, uint64_t, int32_t, uint64_t, uint64_t, std::string) {}
}
