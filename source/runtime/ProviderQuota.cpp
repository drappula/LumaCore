// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "ProviderQuota.h"
#include "DepotCachePublisher.h"
#include <algorithm>
#include <sstream>
#include <windows.h>
#include <toml++/toml.hpp>

namespace {
    int64_t Epoch() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
    struct LockedState {
        HANDLE file = INVALID_HANDLE_VALUE;
        OVERLAPPED offset{};
        bool locked = false;
        std::filesystem::path path;
        toml::table data;
        LockedState(const std::filesystem::path& root, ManifestUpdate::Deadline deadline,
                    const std::shared_ptr<std::atomic_bool>& cancel) {
            auto cancelled = [&] { return (cancel && cancel->load()) || ManifestUpdate::Clock::now() >= deadline; };
            if (cancelled()) return;
            auto dir = root / L"lumacore/state";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            if (ec || cancelled()) return;
            path = dir / L"provider_usage.toml";
            file = CreateFileW((dir / L"provider_usage.lock").c_str(), GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) return;
            do {
                if (cancelled()) return;
                if (LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &offset)) { locked = true; break; }
                if (GetLastError() != ERROR_LOCK_VIOLATION) return;
                Sleep(5);
            } while (ManifestUpdate::Clock::now() < deadline);
            if (!locked || cancelled()) { locked = false; return; }
            std::string bytes;
            if (std::filesystem::exists(path, ec)) {
                if (!DepotCachePublisher::Read(path, 1048576, bytes)) { locked = false; return; }
                try { data = toml::parse(bytes); } catch (...) { locked = false; return; }
                if (data["schema_version"].value_or(int64_t(0)) != 1) { locked = false; return; }
            } else data.insert("schema_version", int64_t(1));
        }
        ~LockedState() {
            if (file != INVALID_HANDLE_VALUE) { UnlockFileEx(file, 0, 1, 0, &offset); CloseHandle(file); }
        }
        toml::table* Bucket(const std::string& account, const std::string& bucket) {
            if (!locked || account.size() != 64 || bucket.empty()) return nullptr;
            if (!data.contains("accounts")) data.insert("accounts", toml::table{});
            auto* accounts = data["accounts"].as_table();
            if (!accounts || accounts->size() > 64) return nullptr;
            if (!accounts->contains(account)) accounts->insert(account, toml::table{});
            auto* a = (*accounts)[account].as_table();
            if (!a) return nullptr;
            if (!a->contains(bucket)) a->insert(bucket, toml::table{});
            return (*a)[bucket].as_table();
        }
        bool Save() {
            std::ostringstream out; out << data; auto body = out.str();
            return body.size() <= 1048576 && DepotCachePublisher::AtomicWrite(path, body);
        }
    };
    toml::table* Reservations(toml::table& bucket) {
        if (!bucket.contains("reservations")) bucket.insert("reservations", toml::table{});
        return bucket["reservations"].as_table();
    }
}
ProviderQuota::Decision ProviderQuota::Reserve(const std::filesystem::path& root, const std::string& account,
    const std::string& bucket, ManifestUpdate::Deadline deadline, const std::shared_ptr<std::atomic_bool>& cancel) {
    LockedState state(root, deadline, cancel);
    auto* t = state.Bucket(account, bucket);
    if (!t) return {};
    auto left = (*t)["remaining"].value_or(int64_t(-1));
    auto reset = (*t)["reset_epoch"].value_or(int64_t(0));
    auto blocked = (*t)["blocked_until"].value_or(int64_t(0));
    if (reset > 0 && reset <= Epoch()) left = -1;
    if (blocked > Epoch() || left == 0) return {false, (std::max)(blocked, reset), 0};
    auto* reservations = Reservations(*t);
    if (!reservations || reservations->size() >= 2048) return {};
    auto seq = (*t)["attempts"].value_or(int64_t(0)) + 1;
    if (seq <= 0) return {};
    t->insert_or_assign("attempts", seq);
    t->insert_or_assign("event_sequence", (*t)["event_sequence"].value_or(int64_t(0)) + 1);
    reservations->insert(std::to_string(seq), toml::table{{"started_epoch", Epoch()}, {"completed_sequence", int64_t(0)}});
    t->insert_or_assign("remaining", left > 0 ? left - 1 : -1);
    return {state.Save(), 0, static_cast<uint64_t>(seq)};
}
uint64_t ProviderQuota::Sequence(const std::filesystem::path& root, const std::string& account,
    const std::string& bucket, ManifestUpdate::Deadline deadline, const std::shared_ptr<std::atomic_bool>& cancel) {
    LockedState state(root, deadline, cancel); auto* t = state.Bucket(account, bucket);
    if (!t) return 0;
    auto sequence = (*t)["event_sequence"].value_or(int64_t(0)) + 1;
    t->insert_or_assign("event_sequence", sequence);
    return state.Save() ? static_cast<uint64_t>(sequence) : 0;
}
bool ProviderQuota::Observe(const std::filesystem::path& root, const std::string& account,
    const std::string& bucket, int64_t left, int64_t reset, uint64_t before, ManifestUpdate::Deadline deadline,
    const std::shared_ptr<std::atomic_bool>& cancel) {
    LockedState state(root, deadline, cancel); auto* t = state.Bucket(account, bucket);
    if (!t || left < 0) return false;
    auto previousProbe = static_cast<uint64_t>((*t)["last_observation_sequence"].value_or(int64_t(0)));
    if (before < previousProbe) return false;
    auto* reservations = Reservations(*t);
    if (!reservations) return false;
    for (auto it = reservations->begin(); it != reservations->end();) {
        auto* reservation = it->second.as_table();
        if (!reservation) return false;
        auto completed = (*reservation)["completed_sequence"].value_or(int64_t(0));
        if (completed > 0 && static_cast<uint64_t>(completed) <= before) it = reservations->erase(it);
        else ++it;
    }
    // Pending and uncertain requests survive every usage probe, including a
    // quota reset. A timeout is not evidence the provider stopped processing.
    auto available = (std::max)(int64_t(0), left - static_cast<int64_t>(reservations->size()));
    t->insert_or_assign("remaining", available);
    t->insert_or_assign("reset_epoch", reset);
    t->insert_or_assign("observed_epoch", Epoch());
    t->insert_or_assign("last_observation_sequence", static_cast<int64_t>(before));
    t->insert_or_assign("blocked_until", left == 0 ? (reset > Epoch() ? reset : Epoch() + 60) : int64_t(0));
    return state.Save();
}
void ProviderQuota::RefundUnsent(const std::filesystem::path& root, const std::string& account,
    const std::string& bucket, uint64_t reservation, ManifestUpdate::Deadline deadline,
    const std::shared_ptr<std::atomic_bool>& cancel) {
    LockedState state(root, deadline, cancel); auto* t = state.Bucket(account, bucket); if (!t) return;
    auto* reservations = Reservations(*t);
    if (!reservations || !reservations->erase(std::to_string(reservation))) return;
    auto left = (*t)["remaining"].value_or(int64_t(-1));
    if (left >= 0) t->insert_or_assign("remaining", left + 1);
    t->insert_or_assign("event_sequence", (*t)["event_sequence"].value_or(int64_t(0)) + 1);
    state.Save();
}
void ProviderQuota::Complete(const std::filesystem::path& root, const std::string& account,
    const std::string& bucket, uint64_t reservation, ManifestUpdate::Deadline deadline,
    const std::shared_ptr<std::atomic_bool>& cancel) {
    LockedState state(root, deadline, cancel); auto* t = state.Bucket(account, bucket); if (!t) return;
    auto* reservations = Reservations(*t);
    auto* entry = reservations ? (*reservations)[std::to_string(reservation)].as_table() : nullptr;
    if (!entry) return;
    auto seq = (*t)["event_sequence"].value_or(int64_t(0)) + 1;
    t->insert_or_assign("event_sequence", seq);
    entry->insert_or_assign("completed_sequence", seq);
    state.Save();
}
