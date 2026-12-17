// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace PatternSources {

    enum class Source { None, UserMirror, LuaTools, Github, Cdn, LegacyGithub, LegacyCdn, Cache };

    struct Mirror {
        Source source;
        const char* prefix;
    };

    // Authoritative feed first. The GitHub and jsDelivr entries serve the same
    // steam-monitor table and only cover an outage of the primary host.
    inline constexpr Mirror kMirrors[] = {
        { Source::LuaTools, "https://git.lua.tools/luatools/steam-monitor/raw/branch/" },
        { Source::Github, "https://raw.githubusercontent.com/madoiscool/steam-monitor/" },
        { Source::Cdn, "https://cdn.jsdelivr.net/gh/madoiscool/steam-monitor@" },
    };

    // LuaTools publishes only the entries its own mod needs. These tables are
    // keyed by the same DLL hash but carry the wider LumaCore hook set, so the
    // native fetcher merges their extra names after the authoritative tables.
    inline constexpr Mirror kSupplementMirrors[] = {
        { Source::LegacyGithub, "https://raw.githubusercontent.com/michelegoku3/MigoReleases/" },
        { Source::LegacyCdn, "https://cdn.jsdelivr.net/gh/michelegoku3/MigoReleases@" },
    };

    inline const char* Name(Source source) {
        switch (source) {
            case Source::None:         return "none";
            case Source::UserMirror:   return "user-mirror";
            case Source::LuaTools:     return "luatools";
            case Source::Github:       return "github";
            case Source::Cdn:          return "cdn";
            case Source::LegacyGithub: return "legacy-github";
            case Source::LegacyCdn:    return "legacy-cdn";
            case Source::Cache:        return "cache";
        }
        return "?";
    }

    inline std::string Url(const Mirror& mirror, std::string_view channel,
                           std::string_view component, std::string_view sha) {
        std::string url(mirror.prefix);
        url.append(channel).append("/").append(component).append("/").append(sha);
        return url + ".toml";
    }

    // A source-specific cache prevents an old feed's valid TOML from suppressing
    // the first LuaTools fetch. Both IPC readers share the same namespace.
    inline std::filesystem::path CacheRoot(const std::filesystem::path& steamRoot) {
        return steamRoot / "lumacore" / "pattern" / "luatools";
    }

} // namespace PatternSources
