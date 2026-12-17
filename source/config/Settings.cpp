// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#include "Settings.h"
#include "runtime/Logger.h"
#include <toml++/toml.hpp>
#include <filesystem>
#include <mutex>
#include <string_view>
#include <algorithm>
#include <atomic>

namespace Settings {

    namespace {
        std::mutex g_reloadLock;
        std::string g_loadedPath;
        std::filesystem::file_time_type g_loadedStamp{};
        bool g_haveStamp = false;
        std::atomic<std::shared_ptr<const ManifestUpdate::Config>> g_manifestConfig{std::make_shared<const ManifestUpdate::Config>()};
        uint64_t g_manifestRevision = 0;

        std::vector<std::string> DefaultManifestUrls()
        {
            return {};
        }

        std::vector<std::string> DefaultManifestTrustedHosts()
        {
            return {
                "manifest.opensteamtool.com",
                "manifest.steam.run",
                "gmrc.wudrm.com",
                "manifest.luastools.xyz",
            };
        }

        void ResetConfigValues()
        {
            logLevel = LogLevel::Debug;
            verbose = true;
            luaPaths.clear();
            patternMirror.clear();
            patternRequireSigned = false;
            manifestFetchUrls = DefaultManifestUrls();
            manifestFetchTrustedHosts = DefaultManifestTrustedHosts();
            manifestFetchTimeoutSec = 12;
            manifestFetchArchiveEnabled = true;
            manifestFetchArchiveUrl = "https://manifest.luastools.xyz/m/{depotid}/{gid}";
            manifestFetchArchiveDir.clear();
            statsEnableApi = true;
            processExtensionEnabled = false;
            processExtensionX86.clear();
            processExtensionX64.clear();
            onlineFixInjectEnabled = true;
            onlineFixShowPresence = true;
            onlineFixMaskApps.clear();
            onlineFixPresenceApps.clear();
            onlineFixExcludeApps.clear();
            steamstubAutoEnabled = false;
            cefDebugPort = 0;
        }

        void RememberStamp(const std::filesystem::path& cfgPath)
        {
            std::error_code ec;
            if (std::filesystem::exists(cfgPath, ec)) {
                g_loadedStamp = std::filesystem::last_write_time(cfgPath, ec);
                g_haveStamp = !ec;
            } else {
                g_haveStamp = false;
            }
        }

        void PublishManifestConfig(const toml::table& table, const std::filesystem::path& root) {
            auto c = std::make_shared<ManifestUpdate::Config>();
            c->revision = ++g_manifestRevision;
            c->steamRoot = root;
            c->codeUrls = manifestFetchUrls;
            c->codeTimeoutSec = std::clamp(manifestFetchTimeoutSec, 1, 60);
            auto bounded = [](const toml::table& t, const char* key, int value, int low, int high) {
                return static_cast<int>(std::clamp(t[key].value_or(int64_t(value)), int64_t(low), int64_t(high)));
            };
            if (auto t = table["manifest_update"].as_table()) {
                c->enabled = (*t)["enabled"].value_or(false);
                if (auto sources = (*t)["sources"].as_array()) {
                    c->sources.clear();
                    for (auto& node : *sources) {
                        if (auto s = node.value<std::string>(); s && c->sources.size() < 8
                            && std::find(c->sources.begin(), c->sources.end(), *s) == c->sources.end()) c->sources.push_back(*s);
                    }
                }
                c->preseedWaitMs = bounded(*t, "preseed_wait_ms", 5000, 0, 10000);
                c->requestDeadlineSec = bounded(*t, "request_deadline_sec", 60, 1, 180);
                c->providerTimeoutSec = bounded(*t, "provider_timeout_sec", 15, 1, 60);
                c->negativeTtlSec = bounded(*t, "negative_ttl_sec", 600, 1, 3600);
                c->maxManifestBytes = bounded(*t, "max_manifest_bytes", 67108864, 1024, 67108864);
                c->maxBundleBytes = bounded(*t, "max_bundle_bytes", 134217728, 1024, 134217728);
                c->credentialsFile = std::filesystem::u8path((*t)["credentials_file"].value_or(std::string("lumacore/provider_credentials.dat")));
                c->archiveUrl = (*t)["archive_url"].value_or(c->archiveUrl);
                c->wudrmUrl = (*t)["free_wudrm_url"].value_or(c->wudrmUrl);
                c->manifestdexUrl = (*t)["free_manifestdex_url"].value_or(c->manifestdexUrl);
                c->steamrunUrl = (*t)["free_steamrun_url"].value_or(c->steamrunUrl);
                c->cdnDirectoryUrl = (*t)["cdn_directory_url"].value_or(c->cdnDirectoryUrl);
                c->cdnManifestUrl = (*t)["cdn_manifest_url"].value_or(c->cdnManifestUrl);
                c->freeCodeTimeoutSec = bounded(*t, "free_code_timeout_sec", 6, 1, 30);
                c->wudrmUserAgent = (*t)["free_wudrm_user_agent"].value_or(c->wudrmUserAgent);
                c->manifestdexUserAgent = (*t)["free_manifestdex_user_agent"].value_or(c->manifestdexUserAgent);
                c->steamrunUserAgent = (*t)["free_steamrun_user_agent"].value_or(c->steamrunUserAgent);
                c->ryuuCredentialType = (*t)["ryuu_credential_type"].value_or(std::string("premium"));
                c->emptyDepotGuard = (*t)["empty_depot_guard"].value_or(false);
                c->backupEnabled = (*t)["backup_enabled"].value_or(false);
                c->restoreOnStart = (*t)["restore_on_start"].value_or(false);
                c->retryDebugDelivery = (*t)["retry_debug_delivery"].value_or(false);
                if (auto dirs = (*t)["local_sources"].as_array()) {
                    for (auto& node : *dirs) if (auto s = node.value<std::string>(); s && c->localSources.size() < 16)
                        c->localSources.push_back(std::filesystem::u8path(*s));
                }
            } else if (auto legacy = table["manifest_fetch"].as_table(); legacy &&
                (legacy->contains("archive_enabled") || legacy->contains("archive_url") || legacy->contains("archive_dir"))) {
                c->enabled = manifestFetchArchiveEnabled;
                c->sources = {"custom"};
                c->archiveUrl = manifestFetchArchiveUrl;
                if (!manifestFetchArchiveDir.empty()) c->localSources.push_back(std::filesystem::u8path(manifestFetchArchiveDir));
                LOG_INFO("Settings: migrated manifest_fetch.archive_* to local-first acquisition; archive_dir is a source");
            }
            if (!c->codeUrls.empty()) LOG_WARN("Settings: manifest_fetch.urls is request-code compatibility; prefer manifest_update");
            g_manifestConfig.store(std::move(c));
        }
    }

    // Lookup table: TOML string → LogLevel enum.
    // Returns the current logLevel unchanged if the input string isn't recognised.
    static LogLevel ParseLogLevel(std::string_view s)
    {
        static const struct { std::string_view name; LogLevel lvl; } kLevels[] = {
            { "trace", LogLevel::Trace },
            { "debug", LogLevel::Debug },
            { "info",  LogLevel::Info  },
            { "warn",  LogLevel::Warn  },
            { "error", LogLevel::Error },
        };
        for (const auto& entry : kLevels)
            if (entry.name == s) return entry.lvl;
        return logLevel;
    }

    static const char* LevelName(LogLevel lvl)
    {
        switch (lvl) {
        case LogLevel::Trace: return "trace";
        case LogLevel::Debug: return "debug";
        case LogLevel::Info:  return "info";
        case LogLevel::Warn:  return "warn";
        case LogLevel::Error: return "error";
        default:              return "unknown";
        }
    }

    static void LoadUnlocked(const std::string& configPath)
    {
        std::filesystem::path cfgPath(configPath);
        g_loadedPath = configPath;
        logDir = (cfgPath.parent_path() / "lumacore").string();
        ResetConfigValues();

        if (!std::filesystem::exists(cfgPath)) {
            PublishManifestConfig({}, cfgPath.parent_path());
            RememberStamp(cfgPath);
            LOG_INFO("Settings: config not found at '{}', using defaults", configPath);
            return;
        }

        try {
            auto tbl = toml::parse_file(configPath);

            // [log]
            if (auto logTbl = tbl["log"].as_table()) {
                if (auto lvl = (*logTbl)["level"].value<std::string>())
                    logLevel = ParseLogLevel(*lvl);
                if (auto v = (*logTbl)["verbose"].value<bool>())
                    verbose = *v;
            }

            // [lua]
            if (auto luaTbl = tbl["lua"].as_table()) {
                if (auto arr = (*luaTbl)["paths"].as_array()) {
                    for (const auto& elem : *arr) {
                        if (auto s = elem.value<std::string>())
                            luaPaths.push_back(*s);
                    }
                }
            }

            // [pattern_fetch]
            if (auto patternTbl = tbl["pattern_fetch"].as_table()) {
                if (auto m = (*patternTbl)["mirror"].value<std::string>())
                    patternMirror = *m;
                if ((*patternTbl).contains("gitflic_enabled"))
                    LOG_INFO("Settings: pattern_fetch.gitflic_enabled is obsolete; patterns use LuaTools and its mirrors");
                if (auto r = (*patternTbl)["require_signed"].value<bool>())
                    patternRequireSigned = *r;
            }

            // [manifest_fetch]
            // - urls = [...] takes priority and replaces the default chain
            // - url = "..." overrides the chain with a single endpoint
            //   (back-compat with the 6.2.x single-URL config)
            // - neither = the 3-default chain in Settings.h stays
            if (auto mfetch = tbl["manifest_fetch"].as_table()) {
                if (auto arr = (*mfetch)["urls"].as_array()) {
                    std::vector<std::string> chain;
                    chain.reserve(arr->size());
                    for (const auto& elem : *arr) {
                        if (auto s = elem.value<std::string>())
                            chain.push_back(*s);
                    }
                    manifestFetchUrls = std::move(chain);
                } else if (auto u = (*mfetch)["url"].value<std::string>()) {
                    manifestFetchUrls = { *u };
                }
                if (auto t = (*mfetch)["timeout_sec"].value<int64_t>())
                    manifestFetchTimeoutSec = static_cast<int>(*t);
                if (auto hosts = (*mfetch)["trusted_hosts"].as_array()) {
                    LOG_WARN("Settings: manifest_fetch.trusted_hosts is obsolete; explicit URLs use same-origin redirects only");
                    std::vector<std::string> allow;
                    allow.reserve(hosts->size());
                    for (const auto& elem : *hosts) {
                        if (auto s = elem.value<std::string>())
                            allow.push_back(*s);
                    }
                    manifestFetchTrustedHosts = std::move(allow);
                }
                if (auto a = (*mfetch)["archive_enabled"].value<bool>())
                    manifestFetchArchiveEnabled = *a;
                if (auto u = (*mfetch)["archive_url"].value<std::string>())
                    manifestFetchArchiveUrl = *u;
                if (auto d = (*mfetch)["archive_dir"].value<std::string>())
                    manifestFetchArchiveDir = *d;
            }

            // [stats]
            if (auto stats = tbl["stats"].as_table()) {
                if (auto enableApi = (*stats)["enable_api"].value<bool>())
                    statsEnableApi = *enableApi;
            }

            // [process_extension]
            if (auto ext = tbl["process_extension"].as_table()) {
                if (auto enabled = (*ext)["enabled"].value<bool>())
                    processExtensionEnabled = *enabled;
                if (auto x86 = (*ext)["x86"].value<std::string>())
                    processExtensionX86 = *x86;
                if (auto x64 = (*ext)["x64"].value<std::string>())
                    processExtensionX64 = *x64;
            }

            // [onlinefix]
            if (auto of = tbl["onlinefix"].as_table()) {
                if (auto v = (*of)["inject_enabled"].value<bool>())
                    onlineFixInjectEnabled = *v;
                if (auto v = (*of)["show_presence"].value<bool>())
                    onlineFixShowPresence = *v;
                auto readApps = [&of](const char* key, std::vector<uint32_t>& out) {
                    auto arr = (*of)[key].as_array();
                    if (!arr) return;
                    out.clear();
                    for (auto& node : *arr) {
                        if (auto v = node.value<int64_t>(); v && *v > 0 && out.size() < 512)
                            out.push_back(static_cast<uint32_t>(*v));
                    }
                };
                readApps("mask_apps", onlineFixMaskApps);
                readApps("presence_apps", onlineFixPresenceApps);
                readApps("exclude_apps", onlineFixExcludeApps);
            }

            // [boot]
            if (auto boot = tbl["boot"].as_table()) {
                if (auto v = (*boot)["diagnostic_popup"].value<bool>())
                    diagnosticPopupEnabled = *v;
            }

            // [steamstub]
            if (auto stub = tbl["steamstub"].as_table()) {
                if (auto v = (*stub)["auto_enabled"].value<bool>())
                    steamstubAutoEnabled = *v;
            }

            // [dev]
            if (auto dev = tbl["dev"].as_table()) {
                if (auto v = (*dev)["cef_debug_port"].value<int64_t>()) {
                    // 0 = off; anything outside the port range is ignored
                    // rather than silently clamped.
                    if (*v <= 0) cefDebugPort = 0;
                    else if (*v <= 65535) cefDebugPort = static_cast<int>(*v);
                }
            }

            PublishManifestConfig(tbl, cfgPath.parent_path());
            std::string urlsLog = std::to_string(manifestFetchUrls.size()) + " configured";

            std::string trustedLog;
            for (const auto& h : manifestFetchTrustedHosts) {
                if (!trustedLog.empty()) trustedLog += ",";
                trustedLog += h;
            }
            if (trustedLog.empty()) trustedLog = "<none>";

            LOG_INFO("Settings: log.level={} log.verbose={} lua.paths_count={} "
                     "pattern_fetch.mirror={} manifest_fetch.urls=[{}] "
                     "manifest_fetch.timeout_sec={} manifest_fetch.trusted_hosts=[{}] "
                     "manifest_fetch.archive_enabled={} manifest_fetch.archive_url={} "
                     "manifest_fetch.archive_dir={} "
                     "stats.enable_api={} process_extension.enabled={} "
                     "onlinefix.inject_enabled={} steamstub.auto_enabled={}",
                     LevelName(logLevel), verbose ? "true" : "false",
                     static_cast<uint32_t>(luaPaths.size()),
                     patternMirror.empty() ? "<none>" : patternMirror,
                     urlsLog,
                     manifestFetchTimeoutSec,
                     trustedLog,
                     manifestFetchArchiveEnabled ? "true" : "false",
                     manifestFetchArchiveUrl.empty() ? "<none>" : "<configured>",
                     manifestFetchArchiveDir.empty() ? "<auto>" : manifestFetchArchiveDir,
                     statsEnableApi ? "true" : "false",
                     processExtensionEnabled ? "true" : "false",
                     onlineFixInjectEnabled ? "true" : "false",
                     steamstubAutoEnabled ? "true" : "false");
            if (cefDebugPort > 0) {
                LOG_INFO("Settings: dev.cef_debug_port={} (steamwebhelper will accept "
                         "DevTools on 127.0.0.1:{})", cefDebugPort, cefDebugPort);
            }
            RememberStamp(cfgPath);

        } catch (const toml::parse_error& e) {
            RememberStamp(cfgPath);
            LOG_WARN("Settings: TOML parse error: {}", e.what());
        } catch (...) {
            RememberStamp(cfgPath);
            LOG_WARN("Settings: load failed, using defaults");
        }
    }

    void Load(const std::string& configPath)
    {
        std::scoped_lock lock(g_reloadLock);
        LoadUnlocked(configPath);
    }

    std::shared_ptr<const ManifestUpdate::Config> ManifestConfig() {
        return g_manifestConfig.load();
    }

    ReloadResult ReloadIfChanged()
    {
        std::scoped_lock lock(g_reloadLock);
        ReloadResult result{};
        if (g_loadedPath.empty())
            return result;

        std::filesystem::path cfgPath(g_loadedPath);
        std::error_code ec;
        if (!std::filesystem::exists(cfgPath, ec)) {
            if (g_haveStamp) {
                LOG_WARN("Settings: config disappeared, reverting hot settings to defaults");
                std::vector<std::string> oldLuaPaths = luaPaths;
                LoadUnlocked(g_loadedPath);
                result.reloaded = true;
                result.luaPathsChanged = oldLuaPaths != luaPaths;
            }
            return result;
        }

        auto current = std::filesystem::last_write_time(cfgPath, ec);
        if (ec)
            return result;
        if (g_haveStamp && current == g_loadedStamp)
            return result;

        LOG_INFO("Settings: config changed, hot-reloading {}", g_loadedPath);
        std::vector<std::string> oldLuaPaths = luaPaths;
        LoadUnlocked(g_loadedPath);
        result.reloaded = true;
        result.luaPathsChanged = oldLuaPaths != luaPaths;
        return result;
    }

}

