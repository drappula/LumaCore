// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#include "hooks/client/OnlineFixInject.h"
#include "hooks/Macros.h"
#include "config/Settings.h"
#include "runtime/HookStatus.h"
#include "runtime/RemoteTools.h"
#include "LumaCoreVersion.h"

#include <algorithm>
#include <atomic>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>
#include <mutex>
#include <string>
#include <string_view>
#include <tlhelp32.h>
#include <unordered_map>
#include <unordered_set>

namespace {

    std::mutex g_queueLock;
    std::unordered_map<std::wstring, AppId_t> g_queue;

    struct PendingRoute {
        AppId_t appId = 0;
        std::wstring launchExe;
        uint64_t queuedAt = 0;
        std::unordered_set<uint32_t> fallbackPids;
    };

    PendingRoute g_pendingRoute;

    std::wstring LowerBasename(LPCWSTR path) {
        if (!path || !*path) return {};
        std::wstring name = std::filesystem::path(path).filename().wstring();
        std::transform(name.begin(), name.end(), name.begin(),
            [](wchar_t c){ return static_cast<wchar_t>(towlower(c)); });
        return name;
    }

    std::wstring ExeFromCmd(LPCWSTR cmd) {
        if (!cmd) return {};
        while (*cmd == L' ' || *cmd == L'\t') ++cmd;
        std::wstring out;
        if (*cmd == L'"') {
            for (++cmd; *cmd && *cmd != L'"'; ++cmd) out.push_back(*cmd);
        } else {
            for (; *cmd && *cmd != L' ' && *cmd != L'\t'; ++cmd) out.push_back(*cmd);
        }
        return out;
    }

    std::string ImageForLog(std::string_view imageName) {
        if (!imageName.empty()) return std::string(imageName);
        return "-";
    }

    // A 32-bit game cannot load a 64-bit DLL; the remote LoadLibrary just fails
    // and the thread wait burns five seconds per attempt. Detect and skip.
    bool Is32BitTarget(HANDLE proc) {
        BOOL wow = FALSE;
        return IsWow64Process(proc, &wow) && wow;
    }

    // The payload is loaded into another process as code, so a stale file from
    // a previous release must never be injected. The payload carries its build
    // tag as a printable literal; reading the file is cheaper and safer than
    // asking the game what it loaded.
    bool PayloadMatchesHost() {
        static std::mutex lock;
        static int cached = -1;      // -1 unknown, 0 mismatch, 1 match
        std::lock_guard<std::mutex> guard(lock);
        if (cached >= 0) return cached == 1;

        if (PayloadPath[0] == 0) return false;
        cached = 0;
        std::ifstream in(PayloadPath, std::ios::binary);
        if (!in) return false;
        std::string blob((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());

        const std::string marker = std::string("LUMACORE_PAYLOAD_VER:") + LUMACORE_VERSION;
        if (blob.find(marker) == std::string::npos) {
            LOG_ONLINEFIX_WARN("payload release mismatch: \"{}\" not found in \"{}\"",
                               marker, PayloadPath);
            return false;
        }
        cached = 1;
        return true;
    }

    std::string NarrowPath(std::wstring_view text) {
        if (text.empty()) return {};
        int needed = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
        if (needed <= 0) return {};
        std::string out(static_cast<size_t>(needed), '\0');
        WideCharToMultiByte(CP_UTF8, 0, text.data(),
                            static_cast<int>(text.size()),
                            out.data(), needed, nullptr, nullptr);
        return out;
    }

    std::wstring WideFromUtf8(std::string_view text) {
        if (text.empty()) return {};
        int needed = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()),
                                         nullptr, 0);
        if (needed <= 0) return {};
        std::wstring out(static_cast<size_t>(needed), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.data(),
                            static_cast<int>(text.size()),
                            out.data(), needed);
        return out;
    }

    AppId_t ClaimPending(LPCWSTR app, LPCWSTR cmd) {
        std::wstring key = LowerBasename(app);
        if (key.empty()) key = LowerBasename(ExeFromCmd(cmd).c_str());
        if (key.empty()) {
            LOG_ONLINEFIX_DEBUG("claim miss exe=(empty)");
            return 0;
        }

        std::lock_guard lk(g_queueLock);
        auto it = g_queue.find(key);
        if (it == g_queue.end()) {
            LOG_ONLINEFIX_DEBUG("claim miss exe={}", NarrowPath(key));
            return 0;
        }
        AppId_t id = it->second;
        g_queue.erase(it);
        LOG_ONLINEFIX_INFO("claim hit appid={} exe={}", id, NarrowPath(key));
        HookStatus::RecordOnlineFixPayload(id, 0, NarrowPath(key), "claimed", "createprocess");
        return id;
    }

    AppId_t ClaimFallbackRoute(uint32_t pid, std::string_view imageName, AppId_t expectedAppId) {
        std::wstring wide = WideFromUtf8(imageName);
        std::wstring key = LowerBasename(wide.c_str());
        std::lock_guard lk(g_queueLock);
        if (!g_pendingRoute.appId) {
            LOG_ONLINEFIX_DEBUG("fallback skip appid={} pid={} exe={} reason=no-pending",
                                expectedAppId, pid, NarrowPath(key));
            return 0;
        }
        if (expectedAppId && g_pendingRoute.appId != expectedAppId) {
            LOG_ONLINEFIX_WARN("fallback skip queued={} expected={} pid={} exe={} reason=appid-mismatch",
                               g_pendingRoute.appId, expectedAppId, pid, NarrowPath(key));
            return 0;
        }
        if (pid && g_pendingRoute.fallbackPids.contains(pid)) {
            LOG_ONLINEFIX_DEBUG("fallback skip appid={} pid={} exe={} reason=already-tried",
                                g_pendingRoute.appId, pid, NarrowPath(key));
            return 0;
        }
        if (pid)
            g_pendingRoute.fallbackPids.insert(pid);
        LOG_ONLINEFIX_INFO("fallback route hit appid={} pid={} launch={} child={}",
                           g_pendingRoute.appId, pid, NarrowPath(g_pendingRoute.launchExe),
                           NarrowPath(key));
        HookStatus::RecordOnlineFixPayload(g_pendingRoute.appId, pid, NarrowPath(key),
                                           "fallback-claimed", "pipewatch-eos");
        return g_pendingRoute.appId;
    }

    using CreateProcessW_t = BOOL(WINAPI*)(LPCWSTR, LPWSTR, LPSECURITY_ATTRIBUTES,
        LPSECURITY_ATTRIBUTES, BOOL, DWORD, LPVOID, LPCWSTR,
        LPSTARTUPINFOW, LPPROCESS_INFORMATION);
    using CreateProcessAsUserW_t = BOOL(WINAPI*)(HANDLE, LPCWSTR, LPWSTR,
        LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES, BOOL, DWORD, LPVOID,
        LPCWSTR, LPSTARTUPINFOW, LPPROCESS_INFORMATION);

    CreateProcessW_t       oCreateProcessW       = nullptr;
    CreateProcessAsUserW_t oCreateProcessAsUserW = nullptr;
    std::atomic_bool       g_spawnHooksInstalled{false};

    bool ContainsWebHelper(LPCWSTR cmd) {
        if (!cmd || !*cmd) return false;
        std::wstring lower(cmd);
        std::transform(lower.begin(), lower.end(), lower.begin(),
            [](wchar_t c){ return static_cast<wchar_t>(towlower(c)); });
        return lower.find(L"steamwebhelper.exe") != std::wstring::npos;
    }

    // True for the steamwebhelper BROWSER process: the exe appears in the
    // command line, there is no --type=<child role> switch, and the flag is
    // not already present (Steam may relaunch the helper).
    bool IsWebHelperBrowser(LPCWSTR cmd) {
        if (!cmd || !*cmd) return false;
        std::wstring lower(cmd);
        std::transform(lower.begin(), lower.end(), lower.begin(),
            [](wchar_t c){ return static_cast<wchar_t>(towlower(c)); });
        if (lower.find(L"steamwebhelper.exe") == std::wstring::npos) return false;
        if (lower.find(L"--type=") != std::wstring::npos) return false;
        if (lower.find(L"--remote-debugging-port") != std::wstring::npos) return false;
        return true;
    }

    // Inline injection matching RemoteInject::LoadDll - VirtualAllocEx +
    // CreateRemoteThread(LoadLibraryW). Uses the process HANDLE from
    // CreateProcess directly (no extra OpenProcess).
    static bool InjectPayload(HANDLE hProcess, LPCWSTR dllPath) {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        if (!k32) return false;
        auto loadLib = reinterpret_cast<LPTHREAD_START_ROUTINE>(
            GetProcAddress(k32, "LoadLibraryW"));
        if (!loadLib) return false;

        const SIZE_T bytes = (wcslen(dllPath) + 1) * sizeof(wchar_t);
        void* mem = VirtualAllocEx(hProcess, nullptr, bytes,
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!mem) return false;

        bool ok = false;
        bool freeMem = true;
        if (WriteProcessMemory(hProcess, mem, dllPath, bytes, nullptr)) {
            HANDLE t = CreateRemoteThread(hProcess, nullptr, 0, loadLib, mem, 0, nullptr);
            if (t) {
                const bool finished = (WaitForSingleObject(t, 5000) == WAIT_OBJECT_0);
                if (finished) {
                    DWORD code = 0;
                    ok = GetExitCodeThread(t, &code) && code != 0;
                } else {
                    // ponytail: LoadLibraryW may still be blocked on the loader
                    // lock and will read this path later; freeing it here crashes
                    // the target in wcslen. Leak the tiny buffer on timeout.
                    freeMem = false;
                }
                CloseHandle(t);
            }
        }
        if (freeMem) VirtualFreeEx(hProcess, mem, 0, MEM_RELEASE);
        return ok;
    }

    BOOL LaunchSuspended(HANDLE token, LPCWSTR app, LPWSTR cmd, LPSECURITY_ATTRIBUTES pa,
               LPSECURITY_ATTRIBUTES ta, BOOL inherit, DWORD flags, LPVOID env,
               LPCWSTR cwd, LPSTARTUPINFOW si, LPPROCESS_INFORMATION pi)
    {
        // CEF DevTools ([dev] cef_debug_port): steamwebhelper is spawned from
        // this process, and only the browser instance (the one without a
        // --type= switch) accepts --remote-debugging-port. Appending it here
        // keeps the injection out of steamui\index.html, which Steam's startup
        // file verification keeps restoring.
        std::wstring cefCmd;
        if (Settings::cefDebugPort > 0 && cmd && IsWebHelperBrowser(cmd)) {
            cefCmd.assign(cmd);
            cefCmd += L" --remote-debugging-port=";
            cefCmd += std::to_wstring(Settings::cefDebugPort);
            cefCmd += L" --remote-allow-origins=*";
            cmd = cefCmd.data();
            LOG_ONLINEFIX_INFO("cef: devtools enabled on 127.0.0.1:{}",
                               Settings::cefDebugPort);
        }

        auto fwd = [&](DWORD f) {
            return token
                ? oCreateProcessAsUserW(token, app, cmd, pa, ta, inherit, f, env, cwd, si, pi)
                : oCreateProcessW(app, cmd, pa, ta, inherit, f, env, cwd, si, pi);
        };

        AppId_t appId = ClaimPending(app, cmd);
        if (!appId) return fwd(flags);
        if (PayloadPath[0] == 0) {
            LOG_ONLINEFIX_WARN("appid={} payload path empty, forwarding without injection", appId);
            return fwd(flags);
        }
        if (!PayloadMatchesHost()) {
            LOG_ONLINEFIX_WARN("appid={} payload release mismatch, forwarding without injection", appId);
            HookStatus::RecordOnlineFixPayload(appId, 0, std::string{},
                                               "skipped-version-mismatch", "createprocess");
            return fwd(flags);
        }

        BOOL ok = fwd(flags | CREATE_SUSPENDED);
        if (!ok) {
            LOG_ONLINEFIX_WARN("appid={} spawn failed err={}", appId, GetLastError());
            return ok;
        }

        if (Is32BitTarget(pi->hProcess)) {
            LOG_ONLINEFIX_INFO("appid={} pid={} is 32-bit; payload is x64, skipped",
                               appId, pi->dwProcessId);
            HookStatus::RecordOnlineFixPayload(appId, pi->dwProcessId, std::string{},
                                               "skipped-x86", "createprocess");
            if (!(flags & CREATE_SUSPENDED)) ResumeThread(pi->hThread);
            return ok;
        }

        wchar_t wPayload[MAX_PATH] = {};
        MultiByteToWideChar(CP_ACP, 0, PayloadPath, -1, wPayload, MAX_PATH);
        bool injected = InjectPayload(pi->hProcess, wPayload);
        LOG_ONLINEFIX_INFO("appid={} pid={} payload {}", appId, pi->dwProcessId,
                           injected ? "loaded" : "FAILED");
        HookStatus::RecordOnlineFixPayload(appId, pi->dwProcessId,
                                           app ? NarrowPath(LowerBasename(app)) : std::string{},
                                           injected ? "claimed-loaded" : "claimed-failed",
                                           "createprocess");

        if (!(flags & CREATE_SUSPENDED)) ResumeThread(pi->hThread);
        return ok;
    }

    BOOL WINAPI hkCreateProcessW(LPCWSTR app, LPWSTR cmd, LPSECURITY_ATTRIBUTES pa,
        LPSECURITY_ATTRIBUTES ta, BOOL inherit, DWORD flags, LPVOID env,
        LPCWSTR cwd, LPSTARTUPINFOW si, LPPROCESS_INFORMATION pi)
    {
        return LaunchSuspended(nullptr, app, cmd, pa, ta, inherit, flags, env, cwd, si, pi);
    }

    BOOL WINAPI hkCreateProcessAsUserW(HANDLE token, LPCWSTR app, LPWSTR cmd,
        LPSECURITY_ATTRIBUTES pa, LPSECURITY_ATTRIBUTES ta, BOOL inherit, DWORD flags,
        LPVOID env, LPCWSTR cwd, LPSTARTUPINFOW si, LPPROCESS_INFORMATION pi)
    {
        return LaunchSuspended(token, app, cmd, pa, ta, inherit, flags, env, cwd, si, pi);
    }

}

namespace {

    void ResetPayloadLogs() {
        namespace fs = std::filesystem;
        fs::path dir = fs::path(Settings::logDir) / "payload";
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
    }

    // Injects LumaCorePayload.dll into every steamwebhelper.exe child of this
    // process. Inside the helper the payload installs the index.html redirect
    // (WebHelperHtmlRedirect.cpp), which is what makes the UI load our menu
    // script without patching a Steam-owned file.
    //
    // Runs for ~60s from early bootstrap because the helper is spawned ~1s in,
    // its children shortly after, and CEF reads the UI document a few seconds
    // later — the hook has to be in place before that read.
    void StartWebHelperInjectorImpl() {
        static std::atomic_bool started{false};
        if (started.exchange(true, std::memory_order_acq_rel)) return;

        std::thread([] {
            std::unordered_set<uint32_t> done;
            for (int tick = 0; tick < 200; ++tick) {
                Sleep(300);
                if (PayloadPath[0] == 0) continue;   // set later in bootstrap

                HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
                if (snap == INVALID_HANDLE_VALUE) continue;
                PROCESSENTRY32W pe{};
                pe.dwSize = sizeof(pe);
                if (Process32FirstW(snap, &pe)) {
                    do {
                        if (_wcsicmp(pe.szExeFile, L"steamwebhelper.exe") != 0) continue;
                        if (pe.th32ParentProcessID != GetCurrentProcessId()) continue;
                        if (!done.insert(pe.th32ProcessID).second) continue;

                        HANDLE proc = OpenProcess(
                            PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                            PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
                            FALSE, pe.th32ProcessID);
                        if (!proc) {
                            LOG_ONLINEFIX_DEBUG("webhelper pid={} open failed err={}",
                                                pe.th32ProcessID, GetLastError());
                            continue;
                        }
                        wchar_t wide[MAX_PATH] = {};
                        MultiByteToWideChar(CP_ACP, 0, PayloadPath, -1, wide, MAX_PATH);
                        const bool ok = InjectPayload(proc, wide);
                        CloseHandle(proc);
                        LOG_ONLINEFIX_INFO("webhelper pid={} payload {}",
                                           pe.th32ProcessID, ok ? "loaded" : "FAILED");
                    } while (Process32NextW(snap, &pe));
                }
                CloseHandle(snap);
            }
        }).detach();
    }

}

namespace OnlineFixInject {

    void StartWebHelperInjector() {
        StartWebHelperInjectorImpl();
    }

    void InstallSpawnHooks() {
        if (g_spawnHooksInstalled.load(std::memory_order_acquire)) return;
        // Two independent reasons to hook process creation: payload injection
        // into game processes, and appending CEF's DevTools flag to
        // steamwebhelper. Either alone is enough.
        const bool havePayload =
            PayloadPath[0] != 0 &&
            GetFileAttributesA(PayloadPath) != INVALID_FILE_ATTRIBUTES;
        const bool wantInject = Settings::onlineFixInjectEnabled && havePayload;
        const bool wantCef = Settings::cefDebugPort > 0;
        if (!wantInject && !wantCef) return;

        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        if (!k32) return;
        oCreateProcessW       = reinterpret_cast<CreateProcessW_t>      (GetProcAddress(k32, "CreateProcessW"));
        oCreateProcessAsUserW = reinterpret_cast<CreateProcessAsUserW_t>(GetProcAddress(k32, "CreateProcessAsUserW"));

        LM_TX_BEGIN();
        if (oCreateProcessW)
            DetourAttach(reinterpret_cast<PVOID*>(&oCreateProcessW),
                         reinterpret_cast<PVOID>(hkCreateProcessW));
        if (oCreateProcessAsUserW)
            DetourAttach(reinterpret_cast<PVOID*>(&oCreateProcessAsUserW),
                         reinterpret_cast<PVOID>(hkCreateProcessAsUserW));
        LM_TX_COMMIT();
        g_spawnHooksInstalled.store(true, std::memory_order_release);
        LOG_ONLINEFIX_INFO("spawn hooks installed inject={} cef_debug={} dll=\"{}\"",
                           wantInject ? "on" : "off", wantCef ? "on" : "off", PayloadPath);
    }

    void Install() {
        const bool havePayload =
            PayloadPath[0] != 0 &&
            GetFileAttributesA(PayloadPath) != INVALID_FILE_ATTRIBUTES;
        const bool wantInject = Settings::onlineFixInjectEnabled && havePayload;

        if (PayloadPath[0] == 0) {
            LOG_ONLINEFIX_WARN("payload path not set; injection disabled");
        } else if (!Settings::onlineFixInjectEnabled) {
            LOG_ONLINEFIX_INFO("online-fix injection disabled by config");
        } else if (!havePayload) {
            LOG_ONLINEFIX_WARN("payload DLL not found at \"{}\"; injection disabled", PayloadPath);
        }

        // Usually already installed by the early call in the bootstrap worker
        // thread; this keeps the normal orchestrator path working too.
        InstallSpawnHooks();
        if (!g_spawnHooksInstalled.load(std::memory_order_acquire)) {
            LOG_ONLINEFIX_INFO("spawn hooks not installed (inject=off cef_debug=off)");
            return;
        }
        if (wantInject) ResetPayloadLogs();
    }

    void Uninstall() {
        if (g_spawnHooksInstalled.exchange(false, std::memory_order_acq_rel)) {
            LM_TX_BEGIN();
            if (oCreateProcessW) {
                DetourDetach(reinterpret_cast<PVOID*>(&oCreateProcessW),
                             reinterpret_cast<PVOID>(hkCreateProcessW));
                oCreateProcessW = nullptr;
            }
            if (oCreateProcessAsUserW) {
                DetourDetach(reinterpret_cast<PVOID*>(&oCreateProcessAsUserW),
                             reinterpret_cast<PVOID>(hkCreateProcessAsUserW));
                oCreateProcessAsUserW = nullptr;
            }
            LM_TX_COMMIT();
        }

        std::lock_guard lk(g_queueLock);
        g_queue.clear();
        g_pendingRoute = {};
    }

    void QueueInjection(const char* exePath, AppId_t realAppId) {
        if (!realAppId || !exePath || !*exePath) return;

        wchar_t wexe[MAX_PATH] = {};
        MultiByteToWideChar(CP_UTF8, 0, exePath, -1, wexe, MAX_PATH);
        std::wstring key = LowerBasename(wexe);
        if (key.empty()) {
            LOG_ONLINEFIX_WARN("queue skipped appid={} exe=\"{}\"", realAppId, exePath);
            return;
        }

        std::lock_guard lk(g_queueLock);
        g_queue[key] = realAppId;
        g_pendingRoute = {};
        g_pendingRoute.appId = realAppId;
        g_pendingRoute.launchExe = key;
        g_pendingRoute.queuedAt = GetTickCount64();
        LOG_ONLINEFIX_INFO("queued appid={} exe={}", realAppId, NarrowPath(key));
        HookStatus::RecordOnlineFixPayload(realAppId, 0, NarrowPath(key), "queued", "manual-route");
    }

    void RecordNoEos(uint32_t pid, const std::string& imageName, AppId_t realAppId) {
        if (!pid || !realAppId) return;
        std::wstring wide = WideFromUtf8(imageName);
        std::wstring key = LowerBasename(wide.c_str());

        std::lock_guard lk(g_queueLock);
        if (g_pendingRoute.appId != realAppId)
            return;
        HookStatus::RecordOnlineFixPayload(realAppId, pid, NarrowPath(key), "no-eos", "pipewatch");
    }

    bool TryFallbackInject(uint32_t pid, const std::string& imageName, AppId_t realAppId) {
        if (!pid || !realAppId) return false;
        AppId_t queuedAppId = ClaimFallbackRoute(pid, imageName, realAppId);
        if (!queuedAppId) return false;

        if (PayloadPath[0] == 0) {
            LOG_ONLINEFIX_WARN("fallback appid={} pid={} payload path empty", queuedAppId, pid);
            HookStatus::RecordOnlineFixPayload(queuedAppId, pid, ImageForLog(imageName),
                                               "fallback-failed", "payload-empty");
            return false;
        }
        if (!Settings::onlineFixInjectEnabled) {
            LOG_ONLINEFIX_INFO("fallback appid={} pid={} injection disabled by config", queuedAppId, pid);
            HookStatus::RecordOnlineFixPayload(queuedAppId, pid, ImageForLog(imageName),
                                               "fallback-disabled", "config");
            return false;
        }
        if (GetFileAttributesA(PayloadPath) == INVALID_FILE_ATTRIBUTES) {
            LOG_ONLINEFIX_WARN("fallback appid={} pid={} payload DLL missing path=\"{}\"",
                               queuedAppId, pid, PayloadPath);
            HookStatus::RecordOnlineFixPayload(queuedAppId, pid, ImageForLog(imageName),
                                               "fallback-failed", "payload-missing");
            return false;
        }
        if (!PayloadMatchesHost()) {
            LOG_ONLINEFIX_WARN("fallback appid={} pid={} payload release mismatch", queuedAppId, pid);
            HookStatus::RecordOnlineFixPayload(queuedAppId, pid, ImageForLog(imageName),
                                               "skipped-version-mismatch", "pipewatch");
            return false;
        }
        {
            HANDLE probe = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (probe) {
                const bool x86 = Is32BitTarget(probe);
                CloseHandle(probe);
                if (x86) {
                    LOG_ONLINEFIX_INFO("fallback appid={} pid={} is 32-bit; payload is x64, skipped",
                                       queuedAppId, pid);
                    HookStatus::RecordOnlineFixPayload(queuedAppId, pid, ImageForLog(imageName),
                                                       "skipped-x86", "pipewatch");
                    return false;
                }
            }
        }

        RemoteTools::LoadResult loaded =
            RemoteTools::LoadLibraryInto(pid, std::filesystem::path(PayloadPath));
        if (loaded.ok) {
            LOG_ONLINEFIX_INFO("fallback appid={} pid={} payload {}",
                               queuedAppId, pid,
                               loaded.alreadyLoaded ? "already-loaded" : "loaded");
            HookStatus::RecordOnlineFixPayload(queuedAppId, pid, ImageForLog(imageName),
                                               loaded.alreadyLoaded ? "fallback-already-loaded" : "fallback-loaded",
                                               "pipewatch-eos");
            return true;
        }

        LOG_ONLINEFIX_WARN("fallback appid={} pid={} payload FAILED err={}",
                           queuedAppId, pid, loaded.error);
        HookStatus::RecordOnlineFixPayload(queuedAppId, pid, ImageForLog(imageName),
                                           "fallback-failed", loaded.error);
        return false;
    }

    bool ForeignMaskPresent(const char* exePath, const char* workDir) {
        // Markers the online-fix.me / SteamFix stack drops next to the game.
        // Any one of them means the game process will spoof Spacewar itself.
        static constexpr const char* kMarkers[] = {
            "OnlineFix64.dll", "OnlineFix.dll", "OnlineFix.ini", "OnlineFix.json",
            "SteamFix64.dll",  "SteamFix.dll",  "SteamFix.ini",
        };

        std::filesystem::path dirs[2];
        auto addDir = [&dirs](const char* raw, int slot) {
            if (!raw || !*raw) return;
            std::string s(raw);
            // Steam passes the executable path quoted.
            if (s.size() >= 2 && s.front() == '"' && s.back() == '"')
                s = s.substr(1, s.size() - 2);
            std::error_code ec;
            std::filesystem::path p = std::filesystem::path(s).parent_path();
            if (!p.empty()) dirs[slot] = std::move(p);
        };
        addDir(exePath, 0);
        {
            std::error_code ec;
            if (workDir && *workDir) dirs[1] = std::filesystem::path(workDir);
        }

        for (const auto& dir : dirs) {
            if (dir.empty()) continue;
            for (const char* marker : kMarkers) {
                std::error_code ec;
                if (std::filesystem::exists(dir / marker, ec) && !ec) {
                    LOG_ONLINEFIX_INFO("foreign 480 mask found: {} (route disabled)",
                                       (dir / marker).string());
                    return true;
                }
            }
        }
        return false;
    }

}
