// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "DepotCachePublisher.h"
#include "ManifestIdentity.h"
#include <algorithm>
#include <array>
#include <mutex>
#include <windows.h>

namespace fs = std::filesystem;
namespace {
    struct File {
        HANDLE h = INVALID_HANDLE_VALUE;
        explicit File(HANDLE v) : h(v) {}
        ~File() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    };
    std::wstring Name(const ManifestUpdate::Request& r) {
        return std::to_wstring(r.depotId) + L"_" + std::to_wstring(r.gid) + L".manifest";
    }
    bool Valid(const fs::path& p, const ManifestUpdate::Request& r, size_t cap) {
        std::string bytes;
        return DepotCachePublisher::Read(p, cap, bytes) && ManifestIdentity::Matches(bytes, r.depotId, r.gid, cap);
    }
    bool BackupRoom(const fs::path& root, size_t bytes) {
        std::error_code ec;
        size_t total = bytes, count = 0;
        auto dir = root / L"lumacore/backup";
        if (!fs::exists(dir, ec)) return !ec;
        for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (++count > 4096) return false;
            if (it.depth() > 1) it.disable_recursion_pending();
            if (it->is_regular_file(ec)) {
                auto size = it->file_size(ec);
                if (ec || size > 256u * 1024u * 1024u - total) return false;
                total += static_cast<size_t>(size);
            }
        }
        return !ec;
    }
    bool Write(const fs::path& dest, std::string_view bytes, const ManifestUpdate::Request* r, size_t cap) {
        std::error_code ec;
        fs::create_directories(dest.parent_path(), ec);
        if (ec) return false;
        static std::atomic<uint64_t> serial{0};
        auto temp = dest;
        temp += L".lc-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
            std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++serial) + L".tmp";
        struct Cleanup { fs::path path; ~Cleanup() { DeleteFileW(path.c_str()); } } cleanup{temp};
        {
            File file(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (file.h == INVALID_HANDLE_VALUE) return false;
            size_t offset = 0;
            while (offset < bytes.size()) {
                DWORD n = static_cast<DWORD>((std::min)(bytes.size() - offset, size_t(1024 * 1024))), written = 0;
                if (!WriteFile(file.h, bytes.data() + offset, n, &written, nullptr) || written != n) return false;
                offset += written;
            }
            if (!FlushFileBuffers(file.h)) return false;
        }
        if (r && (!Valid(temp, *r, cap) || Valid(dest, *r, cap))) return Valid(dest, *r, cap);
        return MoveFileExW(temp.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    }
}

fs::path DepotCachePublisher::Destination(const ManifestUpdate::Config& c, const ManifestUpdate::Request& r) {
    return c.steamRoot / L"depotcache" / Name(r);
}
bool DepotCachePublisher::Read(const fs::path& path, size_t cap, std::string& bytes) {
    bytes.clear();
    File file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                          OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (file.h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file.h, &length) || length.QuadPart <= 0 || uint64_t(length.QuadPart) > cap) return false;
    bytes.resize(static_cast<size_t>(length.QuadPart));
    size_t offset = 0;
    while (offset < bytes.size()) {
        DWORD want = static_cast<DWORD>((std::min)(bytes.size() - offset, size_t(1024 * 1024))), got = 0;
        if (!ReadFile(file.h, bytes.data() + offset, want, &got, nullptr) || got != want) { bytes.clear(); return false; }
        offset += got;
    }
    return true;
}
bool DepotCachePublisher::AtomicWrite(const fs::path& path, std::string_view bytes) {
    return Write(path, bytes, nullptr, 0);
}
bool DepotCachePublisher::Publish(const ManifestUpdate::Config& c, const ManifestUpdate::Request& r, std::string_view bytes) {
    if (!r.depotId || !r.gid || c.steamRoot.empty() || !ManifestIdentity::Matches(bytes, r.depotId, r.gid, c.maxManifestBytes)) return false;
    const auto dest = Destination(c, r);
    if (!Valid(dest, r, c.maxManifestBytes) && !Write(dest, bytes, &r, c.maxManifestBytes)) return false;
    if (c.backupEnabled && r.appId) {
        static std::mutex backupMutex;
        std::unique_lock lock(backupMutex, std::try_to_lock);
        const auto backup = c.steamRoot / L"lumacore/backup" / std::to_wstring(r.appId) / Name(r);
        if (lock && !Valid(backup, r, c.maxManifestBytes) && BackupRoom(c.steamRoot, bytes.size()))
            Write(backup, bytes, &r, c.maxManifestBytes);
    }
    return true;
}
bool DepotCachePublisher::FindLocal(const ManifestUpdate::Config& c, const ManifestUpdate::Request& r) {
    if (Valid(Destination(c, r), r, c.maxManifestBytes)) return true;
    // Steam-root locations are resolved once here; only local_sources entries
    // may arrive as standalone paths, and those are absolute or root-relative.
    std::vector<std::pair<fs::path, bool>> dirs{{c.steamRoot / L"config/depotcache", true}};
    if (r.appId) dirs.push_back({c.steamRoot / L"lumacore/backup" / std::to_wstring(r.appId), true});
    for (const auto& dir : c.localSources) dirs.push_back({dir, dir.is_absolute()});
    for (const auto& [dir, absolute] : dirs) {
        std::string bytes;
        if (Read((absolute ? dir : c.steamRoot / dir) / Name(r), c.maxManifestBytes, bytes)
            && Publish(c, r, bytes)) return true;
    }
    return false;
}
void DepotCachePublisher::Restore(const ManifestUpdate::Config& c, const std::atomic_bool& stop) {
    std::error_code ec;
    size_t count = 0, total = 0;
    for (fs::recursive_directory_iterator it(c.steamRoot / L"lumacore/backup", fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end && !stop && count < 2048 && total < 256u * 1024u * 1024u; it.increment(ec)) {
        if (it.depth() > 1) it.disable_recursion_pending();
        if (!it->is_regular_file(ec) || it->path().extension() != L".manifest") continue;
        ++count;
        std::string bytes;
        ManifestIdentity::Identity id;
        if (!Read(it->path(), c.maxManifestBytes, bytes) || !ManifestIdentity::Inspect(bytes, id, c.maxManifestBytes)) continue;
        total += bytes.size();
        Publish(c, {0, id.depotId, id.gid}, bytes);
    }
}
void DepotCachePublisher::CleanStaging(const fs::path& dir) {
    std::error_code ec;
    size_t count = 0;
    auto cutoff = fs::file_time_type::clock::now() - std::chrono::hours(24);
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end && count++ < 4096; it.increment(ec)) {
        auto name = it->path().filename().wstring();
        auto marker = name.find(L".manifest.lc-");
        if (marker == std::wstring::npos || !name.ends_with(L".tmp") || it->last_write_time(ec) >= cutoff) continue;
        const auto start = marker + 13;
        auto dash = name.find(L'-', start);
        if (dash == std::wstring::npos) continue;
        DWORD pid = static_cast<DWORD>(wcstoul(name.substr(start, dash - start).c_str(), nullptr, 10));
        HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
        bool dead = !process && GetLastError() == ERROR_INVALID_PARAMETER;
        if (process) { dead = WaitForSingleObject(process, 0) == WAIT_OBJECT_0; CloseHandle(process); }
        if (dead) DeleteFileW(it->path().c_str());
    }
}
