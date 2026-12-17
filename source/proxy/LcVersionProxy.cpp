// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
//
// version.dll proxy — EARLY loader for LumaCore.dll.
//
// Why this exists: Steam spawns steamwebhelper.exe ~1s after process start.
// LumaCore's process-creation hooks have to be installed before that, because
// they are what append CEF's --remote-debugging-port to the helper's command
// line ([dev] cef_debug_port). The xinput1_4 proxy is loaded at module index
// ~126 of 143 (Steam pulls XInput in late, when the controller layer starts),
// so the helper was always spawned before the hook existed.
//
// version.dll is a STATIC import of steam.exe and lands at module index ~18,
// i.e. during loader init, before Steam's main(). Loading LumaCore from here
// moves hook installation to ~100ms after process start, which wins the race.
//
// Same contract as the xinput proxy:
//   * forward every export to the real System32\version.dll,
//   * load LumaCore only when the host is steam.exe and this DLL sits beside
//     it, so a copy dropped in a game folder forwards but never injects,
//   * never fail DllMain: a missing LumaCore.dll must not stop Steam booting.

#include <windows.h>

#include <string>

namespace {

    HMODULE g_real = nullptr;
    HMODULE g_self = nullptr;

    // Absolute path to the real version.dll, never resolved through the app
    // directory (that would find this file again).
    HMODULE Real() {
        if (g_real) return g_real;
        wchar_t sys[MAX_PATH] = {};
        const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
        if (!n || n >= MAX_PATH) return nullptr;
        std::wstring path(sys, n);
        path += L"\\version.dll";
        g_real = LoadLibraryW(path.c_str());
        return g_real;
    }

    FARPROC Resolve(const char* name) {
        HMODULE real = Real();
        return real ? GetProcAddress(real, name) : nullptr;
    }

    // Loads LumaCore.dll when this proxy is installed next to steam.exe.
    DWORD WINAPI LoadCoreWorker(LPVOID) {
        wchar_t exePath[MAX_PATH] = {};
        wchar_t selfPath[MAX_PATH] = {};
        const DWORD exeLen = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        const DWORD selfLen = GetModuleFileNameW(g_self, selfPath, MAX_PATH);
        if (!exeLen || exeLen >= MAX_PATH || !selfLen || selfLen >= MAX_PATH) return 0;

        const wchar_t* exeSlash = wcsrchr(exePath, L'\\');
        wchar_t* selfSlash = wcsrchr(selfPath, L'\\');
        if (!exeSlash || !selfSlash) return 0;
        if (_wcsicmp(exeSlash + 1, L"steam.exe") != 0) return 0;   // never inject into a game
        const size_t exeDirLen = static_cast<size_t>(exeSlash - exePath);
        const size_t selfDirLen = static_cast<size_t>(selfSlash - selfPath);
        if (exeDirLen != selfDirLen || _wcsnicmp(exePath, selfPath, exeDirLen) != 0) return 0;

        if (GetModuleHandleW(L"LumaCore.dll")) return 0;   // another proxy got there first

        std::wstring core(selfPath, selfDirLen);
        core += L"\\LumaCore.dll";
        LoadLibraryW(core.c_str());
        return 0;
    }

}  // namespace

extern "C" {

// ── version.dll exports, all forwarded to System32\version.dll ─────────────

DWORD WINAPI LcGetFileVersionInfoSizeA(LPCSTR f, LPDWORD h) {
    using Fn = DWORD(WINAPI*)(LPCSTR, LPDWORD);
    static Fn fn = reinterpret_cast<Fn>(Resolve("GetFileVersionInfoSizeA"));
    return fn ? fn(f, h) : 0;
}

DWORD WINAPI LcGetFileVersionInfoSizeW(LPCWSTR f, LPDWORD h) {
    using Fn = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
    static Fn fn = reinterpret_cast<Fn>(Resolve("GetFileVersionInfoSizeW"));
    return fn ? fn(f, h) : 0;
}

DWORD WINAPI LcGetFileVersionInfoSizeExA(DWORD flags, LPCSTR f, LPDWORD h) {
    using Fn = DWORD(WINAPI*)(DWORD, LPCSTR, LPDWORD);
    static Fn fn = reinterpret_cast<Fn>(Resolve("GetFileVersionInfoSizeExA"));
    return fn ? fn(flags, f, h) : 0;
}

DWORD WINAPI LcGetFileVersionInfoSizeExW(DWORD flags, LPCWSTR f, LPDWORD h) {
    using Fn = DWORD(WINAPI*)(DWORD, LPCWSTR, LPDWORD);
    static Fn fn = reinterpret_cast<Fn>(Resolve("GetFileVersionInfoSizeExW"));
    return fn ? fn(flags, f, h) : 0;
}

BOOL WINAPI LcGetFileVersionInfoA(LPCSTR f, DWORD h, DWORD len, LPVOID data) {
    using Fn = BOOL(WINAPI*)(LPCSTR, DWORD, DWORD, LPVOID);
    static Fn fn = reinterpret_cast<Fn>(Resolve("GetFileVersionInfoA"));
    return fn ? fn(f, h, len, data) : FALSE;
}

BOOL WINAPI LcGetFileVersionInfoW(LPCWSTR f, DWORD h, DWORD len, LPVOID data) {
    using Fn = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
    static Fn fn = reinterpret_cast<Fn>(Resolve("GetFileVersionInfoW"));
    return fn ? fn(f, h, len, data) : FALSE;
}

BOOL WINAPI LcGetFileVersionInfoExA(DWORD flags, LPCSTR f, DWORD h,
                                                        DWORD len, LPVOID data) {
    using Fn = BOOL(WINAPI*)(DWORD, LPCSTR, DWORD, DWORD, LPVOID);
    static Fn fn = reinterpret_cast<Fn>(Resolve("GetFileVersionInfoExA"));
    return fn ? fn(flags, f, h, len, data) : FALSE;
}

BOOL WINAPI LcGetFileVersionInfoExW(DWORD flags, LPCWSTR f, DWORD h,
                                                        DWORD len, LPVOID data) {
    using Fn = BOOL(WINAPI*)(DWORD, LPCWSTR, DWORD, DWORD, LPVOID);
    static Fn fn = reinterpret_cast<Fn>(Resolve("GetFileVersionInfoExW"));
    return fn ? fn(flags, f, h, len, data) : FALSE;
}

BOOL WINAPI LcGetFileVersionInfoByHandle(HANDLE file, DWORD len, LPVOID data) {
    using Fn = BOOL(WINAPI*)(HANDLE, DWORD, LPVOID);
    static Fn fn = reinterpret_cast<Fn>(Resolve("GetFileVersionInfoByHandle"));
    return fn ? fn(file, len, data) : FALSE;
}

BOOL WINAPI LcVerQueryValueA(LPCVOID block, LPCSTR sub, LPVOID* out, PUINT len) {
    using Fn = BOOL(WINAPI*)(LPCVOID, LPCSTR, LPVOID*, PUINT);
    static Fn fn = reinterpret_cast<Fn>(Resolve("VerQueryValueA"));
    return fn ? fn(block, sub, out, len) : FALSE;
}

BOOL WINAPI LcVerQueryValueW(LPCVOID block, LPCWSTR sub, LPVOID* out, PUINT len) {
    using Fn = BOOL(WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);
    static Fn fn = reinterpret_cast<Fn>(Resolve("VerQueryValueW"));
    return fn ? fn(block, sub, out, len) : FALSE;
}

DWORD WINAPI LcVerFindFileA(DWORD flags, LPCSTR file, LPCSTR winDir,
                                                LPCSTR appDir, LPSTR curDir, PUINT curLen,
                                                LPSTR destDir, PUINT destLen) {
    using Fn = DWORD(WINAPI*)(DWORD, LPCSTR, LPCSTR, LPCSTR, LPSTR, PUINT, LPSTR, PUINT);
    static Fn fn = reinterpret_cast<Fn>(Resolve("VerFindFileA"));
    return fn ? fn(flags, file, winDir, appDir, curDir, curLen, destDir, destLen) : 0;
}

DWORD WINAPI LcVerFindFileW(DWORD flags, LPCWSTR file, LPCWSTR winDir,
                                                LPCWSTR appDir, LPWSTR curDir, PUINT curLen,
                                                LPWSTR destDir, PUINT destLen) {
    using Fn = DWORD(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, PUINT, LPWSTR, PUINT);
    static Fn fn = reinterpret_cast<Fn>(Resolve("VerFindFileW"));
    return fn ? fn(flags, file, winDir, appDir, curDir, curLen, destDir, destLen) : 0;
}

DWORD WINAPI LcVerInstallFileA(DWORD flags, LPCSTR src, LPCSTR dest,
                                                   LPCSTR srcDir, LPCSTR destDir, LPSTR tmp,
                                                   PUINT tmpLen, LPSTR out, PUINT outLen) {
    using Fn = DWORD(WINAPI*)(DWORD, LPCSTR, LPCSTR, LPCSTR, LPCSTR, LPSTR, PUINT, LPSTR, PUINT);
    static Fn fn = reinterpret_cast<Fn>(Resolve("VerInstallFileA"));
    return fn ? fn(flags, src, dest, srcDir, destDir, tmp, tmpLen, out, outLen) : 0;
}

DWORD WINAPI LcVerInstallFileW(DWORD flags, LPCWSTR src, LPCWSTR dest,
                                                   LPCWSTR srcDir, LPCWSTR destDir, LPWSTR tmp,
                                                   PUINT tmpLen, LPWSTR out, PUINT outLen) {
    using Fn = DWORD(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, PUINT, LPWSTR, PUINT);
    static Fn fn = reinterpret_cast<Fn>(Resolve("VerInstallFileW"));
    return fn ? fn(flags, src, dest, srcDir, destDir, tmp, tmpLen, out, outLen) : 0;
}

DWORD WINAPI LcVerLanguageNameA(DWORD lang, LPSTR buf, DWORD len) {
    using Fn = DWORD(WINAPI*)(DWORD, LPSTR, DWORD);
    static Fn fn = reinterpret_cast<Fn>(Resolve("VerLanguageNameA"));
    return fn ? fn(lang, buf, len) : 0;
}

DWORD WINAPI LcVerLanguageNameW(DWORD lang, LPWSTR buf, DWORD len) {
    using Fn = DWORD(WINAPI*)(DWORD, LPWSTR, DWORD);
    static Fn fn = reinterpret_cast<Fn>(Resolve("VerLanguageNameW"));
    return fn ? fn(lang, buf, len) : 0;
}

}  // extern "C"

BOOL APIENTRY DllMain(HMODULE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        g_self = self;   // reused by the worker only to locate our own path
        // No LoadLibrary and no I/O here: the loader lock is held. The worker
        // runs as soon as DllMain returns.
        HANDLE t = CreateThread(nullptr, 0, LoadCoreWorker, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
