// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#include "WebHelperHtmlRedirect.h"
#include "LcPayloadLogging.h"

#include <detours.h>
#include <windows.h>

#include <cctype>
#include <algorithm>
#include <filesystem>
#include <mutex>
#include <string>

namespace {

    using CreateFileW_t = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES,
                                          DWORD, DWORD, HANDLE);
    using CreateFileA_t = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES,
                                          DWORD, DWORD, HANDLE);
    using CreateFile2_t = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, DWORD,
                                          LPCREATEFILE2_EXTENDED_PARAMETERS);

    CreateFileW_t oCreateFileW = nullptr;
    CreateFileA_t oCreateFileA = nullptr;
    CreateFile2_t oCreateFile2 = nullptr;

    std::wstring g_patchedPath;              // lumacore\index.patched.html
    std::wstring g_appsPath;                 // steamui\luma-apps.js
    std::wstring g_purgeDir;                 // lumacore\purge
    std::wstring g_manifestStateDir;
    std::mutex    g_purgeMutex;

    bool EndsWithNoCase(const std::wstring& s, const wchar_t* suffix) {
        const size_t n = wcslen(suffix);
        if (s.size() < n) return false;
        return _wcsicmp(s.c_str() + (s.size() - n), suffix) == 0;
    }

    // Absolute, \\?\-prefixed, forward-slash and case variants all end with
    // this tail, so a suffix test covers every spelling CEF may use.
    bool IsSteamUiIndex(const std::wstring& path) {
        return EndsWithNoCase(path, L"\\steamui\\index.html") ||
               EndsWithNoCase(path, L"/steamui/index.html");
    }

    bool PatchedCopyAvailable() {
        return !g_patchedPath.empty() &&
               GetFileAttributesW(g_patchedPath.c_str()) != INVALID_FILE_ATTRIBUTES;
    }

    // ── "Remove this game" signal ────────────────────────────────────────
    // The menu script cannot touch the filesystem, so a confirmed removal
    // fetches /luma-purge-<appid>.js. CEF resolves that against the Steam UI
    // directory, the read lands in this hook, and the appid is turned into a
    // marker file that LumaCore (steam.exe) drains on its RunFrame hook.
    // The read itself is remapped to a real asset so the fetch resolves
    // cleanly instead of 404-ing in the page.
    bool ParsePurgeRequest(const std::wstring& path, unsigned long& appId) {
        static const wchar_t kMarker[] = L"luma-purge-";
        const size_t n = wcslen(kMarker);
        const size_t at = path.rfind(kMarker);
        if (at == std::wstring::npos) return false;
        size_t start = at + n;
        size_t end = start;
        while (end < path.size() && iswdigit(path[end])) ++end;
        if (end == start || end + 3 > path.size()) return false;
        if (_wcsnicmp(path.c_str() + end, L".js", 3) != 0) return false;
        appId = wcstoul(path.substr(start, end - start).c_str(), nullptr, 10);
        return appId > 0;
    }

    // Touch-only: an empty file is the signal; the drain deletes it.
    void QueuePurgeMarker(unsigned long appId) {
        if (g_purgeDir.empty()) return;
        std::lock_guard<std::mutex> lock(g_purgeMutex);
        std::error_code ec;
        std::filesystem::create_directories(g_purgeDir, ec);
        const std::wstring marker =
            g_purgeDir + L"\\" + std::to_wstring(appId) + L".req";
        const HANDLE h = oCreateFileW
            ? oCreateFileW(marker.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)
            : CreateFileW(marker.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }

    // Shared decision for the W/A/2 hook variants. Returns the path the read
    // should actually use.
    const wchar_t* RemapW(const wchar_t* name) {
        if (!name || !*name) return name;
        std::wstring path(name);
        const auto file = std::filesystem::path(path).filename().wstring();
        if (file == L"luma-manifest-ready.js") {
            std::error_code ec;
            std::filesystem::create_directories(g_manifestStateDir, ec);
            auto marker = std::filesystem::path(g_manifestStateDir) / L"manifest-companion-ready";
            HANDLE h = oCreateFileW(marker.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            return g_appsPath.c_str();
        }
        const std::wstring prefix = L"luma-manifest-ack-";
        if (file.starts_with(prefix) && file.ends_with(L".js")) {
            const auto id = file.substr(prefix.size(), file.size() - prefix.size() - 3);
            if (!id.empty() && id.size() < 80 && id.find_first_not_of(L"0123456789-") == std::wstring::npos
                && std::count(id.begin(), id.end(), L'-') == 2) {
                std::error_code ec;
                std::filesystem::create_directories(g_manifestStateDir, ec);
                auto marker = std::filesystem::path(g_manifestStateDir) / (L"manifest-ack-" + id);
                HANDLE h = oCreateFileW(marker.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
                return g_appsPath.c_str();
            }
        }
        unsigned long appId = 0;
        if (ParsePurgeRequest(path, appId)) {
            QueuePurgeMarker(appId);
            if (!g_appsPath.empty()) return g_appsPath.c_str();
            return name;  // marker queued anyway; let the read fail quietly
        }
        if (IsSteamUiIndex(path) && PatchedCopyAvailable()) {
            PayloadLog::Write("redirect index.html -> lumacore\\index.patched.html");
            return g_patchedPath.c_str();
        }
        return name;
    }

    HANDLE WINAPI hkCreateFileW(LPCWSTR name, DWORD access, DWORD share,
                                LPSECURITY_ATTRIBUTES sa, DWORD disposition,
                                DWORD flags, HANDLE tmpl) {
        if (!oCreateFileW) return INVALID_HANDLE_VALUE;
        return oCreateFileW(RemapW(name), access, share, sa, disposition, flags, tmpl);
    }

    HANDLE WINAPI hkCreateFileA(LPCSTR name, DWORD access, DWORD share,
                                LPSECURITY_ATTRIBUTES sa, DWORD disposition,
                                DWORD flags, HANDLE tmpl) {
        if (name && *name) {
            wchar_t wide[MAX_PATH * 2] = {};
            if (MultiByteToWideChar(CP_ACP, 0, name, -1, wide, _countof(wide)) > 0) {
                std::wstring path(wide);
                unsigned long appId = 0;
                if (ParsePurgeRequest(path, appId)) {
                    QueuePurgeMarker(appId);
                    if (!g_appsPath.empty() && oCreateFileW) {
                        return oCreateFileW(g_appsPath.c_str(), access, share, sa,
                                            disposition, flags, tmpl);
                    }
                } else if (IsSteamUiIndex(path) && PatchedCopyAvailable() && oCreateFileW) {
                    PayloadLog::Write("redirect index.html (A) -> patched copy");
                    return oCreateFileW(g_patchedPath.c_str(), access, share, sa,
                                        disposition, flags, tmpl);
                }
            }
        }
        if (!oCreateFileA) return INVALID_HANDLE_VALUE;
        return oCreateFileA(name, access, share, sa, disposition, flags, tmpl);
    }

    HANDLE WINAPI hkCreateFile2(LPCWSTR name, DWORD access, DWORD share,
                                DWORD disposition, LPCREATEFILE2_EXTENDED_PARAMETERS params) {
        if (!oCreateFile2) return INVALID_HANDLE_VALUE;
        return oCreateFile2(RemapW(name), access, share, disposition, params);
    }

}  // namespace

namespace WebHelperHtml {

    void Install(HMODULE self) {
        wchar_t selfPath[MAX_PATH] = {};
        if (!GetModuleFileNameW(self, selfPath, MAX_PATH)) return;

        const std::filesystem::path steamDir =
            std::filesystem::path(selfPath).parent_path();
        g_patchedPath = (steamDir / "lumacore" / "index.patched.html").wstring();
        g_appsPath    = (steamDir / "steamui" / "luma-apps.js").wstring();
        g_purgeDir    = (steamDir / "lumacore" / "purge").wstring();
        g_manifestStateDir = (steamDir / "lumacore" / "state").wstring();

        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        if (!k32) return;
        oCreateFileW = reinterpret_cast<CreateFileW_t>(GetProcAddress(k32, "CreateFileW"));
        oCreateFileA = reinterpret_cast<CreateFileA_t>(GetProcAddress(k32, "CreateFileA"));
        oCreateFile2 = reinterpret_cast<CreateFile2_t>(GetProcAddress(k32, "CreateFile2"));

        DetourTransactionBegin();
        DetourUpdateThread(GetCurrentThread());
        if (oCreateFileW) DetourAttach(reinterpret_cast<PVOID*>(&oCreateFileW),
                                       reinterpret_cast<PVOID>(hkCreateFileW));
        if (oCreateFileA) DetourAttach(reinterpret_cast<PVOID*>(&oCreateFileA),
                                       reinterpret_cast<PVOID>(hkCreateFileA));
        if (oCreateFile2) DetourAttach(reinterpret_cast<PVOID*>(&oCreateFile2),
                                       reinterpret_cast<PVOID>(hkCreateFile2));
        const LONG rc = DetourTransactionCommit();

        PayloadLog::Write(rc == NO_ERROR
            ? "webhelper: index.html redirect installed"
            : "webhelper: index.html redirect FAILED");
    }

}  // namespace WebHelperHtml
