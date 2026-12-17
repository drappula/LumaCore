// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "ManifestFetch.h"
#include "DepotCachePublisher.h"
#include "HookStatus.h"
#include "ManifestContext.h"
#include "ManifestRetry.h"
#include "Logger.h"
#include "config/Settings.h"
#include "config/LuaLoader.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <windows.h>
#include <nlohmann/json.hpp>
#include <toml++/toml.hpp>

using namespace ManifestUpdate;
const char* ManifestUpdate::Name(Reason r) {
    switch (r) {
    case Reason::None: return "ready";
    case Reason::Disabled: return "disabled";
    case Reason::InvalidRequest: return "invalid-request";
    case Reason::Saturated: return "saturated";
    case Reason::Stopped: return "stopped";
    case Reason::Missing: return "missing";
    case Reason::InvalidContent: return "invalid-content";
    case Reason::Network: return "network";
    case Reason::Deadline: return "deadline";
    case Reason::CredentialsMissing: return "credentials-missing";
    case Reason::CredentialsInvalid: return "credentials-invalid";
    case Reason::Quota: return "quota";
    case Reason::Capability: return "capability-unavailable";
    case Reason::BranchUnknown: return "branch-unverified";
    case Reason::Filesystem: return "filesystem";
    case Reason::Busy: return "busy";
    }
    return "unknown";
}

namespace {
    constexpr size_t kStateLimit = 256;
    constexpr size_t kQueueLimit = 64;
    constexpr std::array<int, 6> kRetrySeconds{30, 60, 120, 300, 600, 900};
    int64_t Epoch() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
    DWORD Remaining(Deadline deadline) {
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        return static_cast<DWORD>(std::clamp(ms, int64_t(0), int64_t(MAXDWORD - 1)));
    }
}
struct ManifestFetch::Acquisition::Impl {
    struct Job {
        Request request;
        Request nextRequest;
        HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::atomic<State> state{State::Pending};
        std::atomic<Reason> reason{Reason::None};
        std::shared_ptr<std::atomic<uint64_t>> hookOutcome = std::make_shared<std::atomic<uint64_t>>(0);
        bool queued = true, running = false, demand = true;
        bool restart = false, contextChanged = false;
        unsigned attempts = 0, passes = 0;
        Deadline due = Clock::now(), touched = Clock::now();
        Deadline attemptDeadline{};
        Deadline expires = Clock::now() + std::chrono::hours(1);
        std::shared_ptr<std::atomic_bool> cancel = std::make_shared<std::atomic_bool>(false);
        ~Job() { if (event) CloseHandle(event); }
    };
    std::timed_mutex mutex;
    std::condition_variable_any wake;
    std::map<std::pair<uint32_t, uint64_t>, std::shared_ptr<Job>> jobs;
    std::deque<std::shared_ptr<Job>> demandQueue, prefetchQueue;
    std::shared_ptr<const Config> config;
    ManifestProviders::Router providers;
    std::atomic_bool stopped{false};
    std::array<std::thread, 2> workers;
    bool restored = false;
    explicit Impl(std::shared_ptr<const Config> c, ManifestProviders::Transport t) : config(std::move(c)), providers(std::move(t)) {}
    void Queue(const std::shared_ptr<Job>& job) {
        job->cancel = std::make_shared<std::atomic_bool>(false);
        job->attemptDeadline = Clock::now() + std::chrono::seconds(config->requestDeadlineSec);
        job->queued = true; job->state = State::Pending; job->reason = Reason::None;
        ResetEvent(job->event);
        (job->demand ? demandQueue : prefetchQueue).push_back(job);
    }
    void Worker() {
        for (;;) {
            std::shared_ptr<Job> job;
            std::shared_ptr<const Config> c;
            bool restore = false;
            {
                std::unique_lock lock(mutex);
                while (!stopped) {
                    c = config;
                    auto now = Clock::now();
                    for (auto it = jobs.begin(); it != jobs.end();) {
                        auto& j = it->second;
                        if (!j->running && !j->queued && j->expires <= now && j->hookOutcome.use_count() == 1
                            && !j->hookOutcome->load()) { it = jobs.erase(it); continue; }
                        if (c->enabled && !j->running && !j->queued && j->state == State::Unavailable
                            && j->due <= now && j->attempts <= kRetrySeconds.size()
                            && demandQueue.size() + prefetchQueue.size() < kQueueLimit)
                            Queue(j);
                        ++it;
                    }
                    if (!demandQueue.empty()) { job = demandQueue.front(); demandQueue.pop_front(); }
                    else if (!prefetchQueue.empty()) { job = prefetchQueue.front(); prefetchQueue.pop_front(); }
                    if (job) {
                        job->queued = false; job->running = true;
                        if (job->contextChanged) { job->request = job->nextRequest; job->contextChanged = false; }
                        if (job->restart && c->enabled) {
                            job->cancel = std::make_shared<std::atomic_bool>(false); job->restart = false;
                        }
                        break;
                    }
                    if (!restored && c->enabled) { restored = true; restore = c->restoreOnStart; break; }
                    wake.wait_for(lock, std::chrono::seconds(1));
                }
                if (stopped) return;
            }
            if (!job) {
                try {
                    if (restore) DepotCachePublisher::Restore(*c, stopped);
                    else DepotCachePublisher::CleanStaging(c->steamRoot / L"depotcache");
                } catch (...) { LOG_MANIFESTCH_WARN("Manifest maintenance failed"); }
                continue;
            }
            Result result{State::Unavailable, Reason::Missing};
            ManifestProviders::Outcome outcome;
            const auto deadline = job->attemptDeadline;
            try {
                if (!c->enabled) result.reason = Reason::Disabled;
                else if (job->cancel->load()) result.reason = Reason::Stopped;
                else if (Clock::now() >= deadline) result.reason = Reason::Deadline;
                else if (DepotCachePublisher::FindLocal(*c, job->request)) result = {State::Ready, Reason::None};
                else {
                    HookStatus::RecordManifestAcquisition(job->request.appId, job->request.depotId, job->request.gid, "fetching", {}, {}, 0);
                    auto credentials = ProviderCredentials::Load(c->credentialsFile.is_absolute() ? c->credentialsFile : c->steamRoot / c->credentialsFile);
                    outcome = providers.Fetch(*c, job->request, credentials, deadline, job->cancel);
                    if (!outcome.bytes.empty() && !job->cancel->load() && Clock::now() < deadline) {
                        result = DepotCachePublisher::Publish(*c, job->request, outcome.bytes)
                            ? Result{State::Ready, Reason::None} : Result{State::Unavailable, Reason::Filesystem};
                    } else result.reason = outcome.reason;
                }
            } catch (...) { result.reason = Reason::Filesystem; }
            if (result.state == State::Ready) ManifestRetry::Published(job->request);
            int64_t retry = 0;
            const auto completedRequest = job->request;
            {
                std::lock_guard lock(mutex);
                job->running = false;
                if (outcome.attempted) ++job->attempts;
                ++job->passes;
                job->due = (Deadline::max)();
                if (!stopped && config->enabled && (job->restart || job->contextChanged) && result.state != State::Ready) {
                    if (job->contextChanged) { job->request = job->nextRequest; job->contextChanged = false; }
                    job->cancel = std::make_shared<std::atomic_bool>(false);
                    job->restart = false;
                    job->attempts = job->passes = 0;
                    job->due = Clock::now();
                    retry = Epoch();
                    result = {State::Unavailable, Reason::Busy};
                } else if (result.state != State::Ready && job->attempts <= kRetrySeconds.size()
                    && !stopped && config->enabled && !job->cancel->load()) {
                    int delay = kRetrySeconds[job->attempts ? job->attempts - 1 : 0];
                    if (outcome.retryEpoch > Epoch()) delay = static_cast<int>((std::min)(outcome.retryEpoch - Epoch(), int64_t(604800)));
                    job->due = Clock::now() + std::chrono::seconds(delay);
                    retry = Epoch() + delay;
                }
                job->touched = Clock::now();
                job->reason = result.reason; job->state = result.state;
                SetEvent(job->event);
            }
            HookStatus::RecordManifestAcquisition(completedRequest.appId, completedRequest.depotId, completedRequest.gid,
                result.state == State::Ready ? "ready" : "unavailable", outcome.provider, Name(result.reason), retry);
            LOG_MANIFESTCH_INFO("Manifest acquisition app={} depot={} gid={} state={} reason={} provider={} retry={}",
                completedRequest.appId, completedRequest.depotId, completedRequest.gid,
                result.state == State::Ready ? "ready" : "unavailable", Name(result.reason), outcome.provider, retry);
        }
    }
};

ManifestFetch::Acquisition::Acquisition(std::shared_ptr<const Config> c, ManifestProviders::Transport transport)
    : impl(std::make_unique<Impl>(std::move(c), std::move(transport))) {
    try { for (auto& worker : impl->workers) worker = std::thread([this] { impl->Worker(); }); }
    catch (...) { Stop(); throw; }
}
ManifestFetch::Acquisition::~Acquisition() { Stop(); }
Result ManifestFetch::Acquisition::EnsureAvailable(const Request& r, Deadline deadline, bool demand) {
    if (!r.appId || !r.depotId || !r.gid || r.branch.size() > 128) return {State::Unavailable, Reason::InvalidRequest};
    std::shared_ptr<Impl::Job> job;
    std::shared_ptr<std::atomic<uint64_t>> outcome;
    {
        std::unique_lock<std::timed_mutex> lock(impl->mutex, std::defer_lock);
        if (!(deadline > Clock::now() ? lock.try_lock_until(deadline) : lock.try_lock())) return {State::Pending, Reason::Busy};
        if (impl->stopped) return {State::Unavailable, Reason::Stopped};
        if (!impl->config->enabled) return {State::Unavailable, Reason::Disabled};
        const auto key = std::make_pair(r.depotId, r.gid);
        auto it = impl->jobs.find(key);
        if (it != impl->jobs.end()) {
            job = it->second;
            job->demand = job->demand || demand;
            if (r.branchVerified && (!job->request.branchVerified || job->request.branch != r.branch || job->request.appId != r.appId)) {
                if (job->running) { job->nextRequest = r; job->contextChanged = true; }
                else {
                    job->request = r;
                    if (!job->queued && job->state == State::Unavailable) {
                        job->due = Clock::now(); job->attempts = job->passes = 0;
                    }
                }
            }
            if (job->queued && demand) {
                auto q = std::find(impl->prefetchQueue.begin(), impl->prefetchQueue.end(), job);
                if (q != impl->prefetchQueue.end()) { impl->prefetchQueue.erase(q); impl->demandQueue.push_back(job); }
            }
            if (!job->running && !job->queued && job->state == State::Ready
                && Clock::now() - job->touched > std::chrono::seconds(1)) {
                if (impl->demandQueue.size() + impl->prefetchQueue.size() >= kQueueLimit) return {State::Unavailable, Reason::Saturated};
                job->attempts = job->passes = 0; impl->Queue(job);
            }
        } else {
            if (impl->jobs.size() >= kStateLimit) {
                auto victim = std::find_if(impl->jobs.begin(), impl->jobs.end(), [](auto& e) {
                    return !e.second->running && !e.second->queued && e.second->state == State::Ready
                        && e.second->hookOutcome.use_count() == 1 && !e.second->hookOutcome->load();
                });
                if (victim != impl->jobs.end()) impl->jobs.erase(victim);
            }
            if (impl->jobs.size() >= kStateLimit || impl->demandQueue.size() + impl->prefetchQueue.size() >= kQueueLimit)
                return {State::Unavailable, Reason::Saturated};
            job = std::make_shared<Impl::Job>();
            if (!job->event) return {State::Unavailable, Reason::Saturated};
            job->request = r; job->demand = demand;
            impl->jobs.emplace(key, job); impl->Queue(job);
        }
        outcome = job->hookOutcome;
    }
    impl->wake.notify_one();
    if (WaitForSingleObject(job->event, Remaining(deadline)) != WAIT_OBJECT_0) return {State::Pending, Reason::Deadline, std::move(outcome)};
    return {job->state.load(), job->reason.load(), std::move(outcome)};
}
std::vector<std::pair<Request, int32_t>> ManifestFetch::Acquisition::DrainHookResults() {
    std::vector<std::pair<Request, int32_t>> results;
    std::lock_guard lock(impl->mutex);
    for (auto& [key, job] : impl->jobs) {
        auto packed = job->hookOutcome->exchange(0);
        if (!packed) continue;
        auto request = job->request;
        request.appId = static_cast<uint32_t>(packed >> 32);
        results.emplace_back(std::move(request), static_cast<int32_t>(packed));
    }
    return results;
}
void ManifestFetch::Acquisition::Configure(std::shared_ptr<const Config> c) {
    std::lock_guard lock(impl->mutex);
    impl->config = std::move(c);
    for (auto& [key, job] : impl->jobs) {
        if (!impl->config->enabled) job->cancel->store(true);
        else if (job->state != State::Ready) {
            job->restart = true;
            if (!job->running) {
                job->cancel = std::make_shared<std::atomic_bool>(false);
                job->restart = false;
                job->passes = job->attempts = 0; job->due = Clock::now(); job->expires = Clock::now() + std::chrono::hours(1);
            }
        }
    }
    impl->wake.notify_all();
}
void ManifestFetch::Acquisition::Retry(uint32_t depot, uint64_t gid) {
    impl->providers.Retry(depot, gid);
    std::lock_guard lock(impl->mutex);
    for (auto& [key, job] : impl->jobs) if ((!depot || key.first == depot) && (!gid || key.second == gid)) {
        if (job->running) { job->restart = true; continue; }
        job->attempts = job->passes = 0;
        if (!job->queued) job->state = State::Unavailable;
        job->due = Clock::now();
        job->expires = Clock::now() + std::chrono::hours(1);
        job->cancel = std::make_shared<std::atomic_bool>(false);
    }
    impl->wake.notify_all();
}
void ManifestFetch::Acquisition::Stop() {
    if (impl->stopped.exchange(true)) return;
    {
        std::lock_guard lock(impl->mutex);
        for (auto& [key, job] : impl->jobs) {
            job->cancel->store(true); job->reason = Reason::Stopped; job->state = State::Unavailable; SetEvent(job->event);
        }
    }
    impl->wake.notify_all();
    for (auto& worker : impl->workers) if (worker.joinable()) CancelSynchronousIo(worker.native_handle());
    for (auto& worker : impl->workers) if (worker.joinable()) worker.join();
}

namespace {
    // Process-lifetime owner: pinned DLLs cannot run joining destructors under
    // the loader lock. Stop is an explicit outside-DllMain operation.
    struct Runtime {
        std::atomic<std::shared_ptr<ManifestFetch::Acquisition>> acquisition;
        std::atomic_bool stop{false};
        std::atomic_bool attached{false};
        std::thread monitor;
        std::filesystem::path root;
        struct HookEvent { Request r; Result result; int32_t original; uint64_t waitUs, originalUs; };
        std::mutex eventsMutex;
        std::deque<HookEvent> events;
    };
    Runtime& Live() { static auto* r = new Runtime; return *r; }
}
void ManifestFetch::Start(const std::filesystem::path& root) {
    auto& live = Live();
    if (live.acquisition.load()) return;
    live.root = root; live.stop = false;
    auto c = std::make_shared<Config>(*Settings::ManifestConfig()); c->steamRoot = root;
    live.acquisition.store(std::make_shared<Acquisition>(c));
    live.monitor = std::thread([&live] {
        uint64_t revision = 0;
        std::string credentialRevision;
        std::filesystem::file_time_type retryStamp{};
        while (!live.stop) {
          try {
            Settings::ReloadIfChanged();
            auto config = Settings::ManifestConfig();
            auto keys = ProviderCredentials::Load(config->credentialsFile.is_absolute() ? config->credentialsFile : live.root / config->credentialsFile);
            auto acquisition = live.acquisition.load();
            if (acquisition && (revision != config->revision || credentialRevision != keys->revision)) {
                auto copy = std::make_shared<Config>(*config); copy->steamRoot = live.root;
                acquisition->Configure(copy);
                if (credentialRevision != keys->revision) acquisition->Retry(0, 0);
                revision = config->revision; credentialRevision = keys->revision;
            }
            std::deque<Runtime::HookEvent> events;
            if (acquisition) for (const auto& [request, result] : acquisition->DrainHookResults())
                ManifestRetry::Observed(request, result);
            { std::lock_guard lock(live.eventsMutex); events.swap(live.events); }
            for (const auto& e : events) {
                HookStatus::RecordManifestHook(live.attached,
                e.r.appId, e.r.depotId, e.r.gid, e.original, e.waitUs, e.originalUs,
                e.result.state == State::Ready ? "ready-before-original" : e.result.state == State::Pending ? "late-publication-possible" : Name(e.result.reason));
            }
            ManifestRetry::Tick(live.root, config->enabled, config->retryDebugDelivery ? Settings::cefDebugPort : 0);
            std::error_code ec;
            auto path = live.root / L"lumacore/state/manifest_retry.toml";
            auto stamp = std::filesystem::last_write_time(path, ec);
            if (!ec && stamp != retryStamp) {
                retryStamp = stamp;
                std::string bytes;
                if (acquisition && DepotCachePublisher::Read(path, 4096, bytes)) {
                    auto command = toml::parse(bytes);
                    auto depot = command["depot_id"].value_or(int64_t(0));
                    auto gid = command["gid"].value_or(std::string{});
                    uint64_t manifest = 0;
                    auto parsed = std::from_chars(gid.data(), gid.data() + gid.size(), manifest);
                    if (command["schema_version"].value_or(int64_t(0)) == 1 && depot > 0 && depot <= UINT32_MAX
                        && parsed.ec == std::errc{} && parsed.ptr == gid.data() + gid.size() && manifest) {
                        acquisition->Retry(static_cast<uint32_t>(depot), manifest);
                    }
                }
            }
          } catch (...) { LOG_MANIFESTCH_WARN("Manifest runtime refresh failed"); }
            for (int i = 0; i < 20 && !live.stop; ++i) Sleep(100);
        }
    });
}
void ManifestFetch::Stop() {
    auto& live = Live(); live.stop = true;
    auto acquisition = live.acquisition.load();
    if (acquisition) acquisition->Stop();
    if (live.monitor.joinable()) live.monitor.join();
    ManifestRetry::Stop(live.root);
    live.acquisition.store({});
}
Result ManifestFetch::EnsureAvailable(const Request& r, Deadline deadline) {
    auto a = Live().acquisition.load();
    return a ? a->EnsureAvailable(r, deadline) : Result{State::Unavailable, Reason::Stopped};
}
void ManifestFetch::Enqueue(const Request& r) {
    auto a = Live().acquisition.load();
    if (a) a->EnsureAvailable(r, Clock::now(), false);
}
void ManifestFetch::SetHookCoverage(bool attached) {
    Live().attached = attached;
    HookStatus::RecordManifestHook(attached, 0, 0, 0, 0, 0, 0, attached ? "awaiting-live-proof" : "missing-hook");
}
void ManifestFetch::RecordHookResult(const Request& r, Result result, int32_t original, uint64_t waitUs, uint64_t originalUs) {
    if (result.hookOutcome) result.hookOutcome->store((uint64_t(r.appId) << 32) | static_cast<uint32_t>(original));
    result.hookOutcome.reset();
    auto& live = Live();
    std::unique_lock lock(live.eventsMutex, std::try_to_lock);
    if (lock && live.events.size() < 64) live.events.push_back({r, result, original, waitUs, originalUs});
}

namespace {
    struct CodeRequest { Request r; Deadline deadline; };
    std::mutex g_codeMutex;
    std::map<uint64_t, CodeRequest> g_codeRequests;
    std::optional<uint64_t> ParseCode(std::string_view body) {
        while (!body.empty() && std::isspace(static_cast<unsigned char>(body.front()))) body.remove_prefix(1);
        while (!body.empty() && std::isspace(static_cast<unsigned char>(body.back()))) body.remove_suffix(1);
        uint64_t value = 0;
        auto parsed = std::from_chars(body.data(), body.data() + body.size(), value);
        if (parsed.ec == std::errc{} && parsed.ptr == body.data() + body.size() && value) return value;
        auto json = nlohmann::json::parse(body, nullptr, false);
        if (json.is_object()) for (const char* key : {"manifest_request_code", "content", "code"}) {
            auto it = json.find(key);
            if (it == json.end()) continue;
            if (it->is_number_unsigned() && it->get<uint64_t>()) return it->get<uint64_t>();
            if (it->is_string()) {
                auto s = it->get<std::string>(); uint64_t code = 0;
                auto p = std::from_chars(s.data(), s.data() + s.size(), code);
                if (p.ec == std::errc{} && p.ptr == s.data() + s.size() && code) return code;
            }
        }
        return std::nullopt;
    }
}
void ManifestFetch::Submit(uint64_t job, uint64_t gid, uint32_t app, uint32_t depot) {
    auto config = Settings::ManifestConfig();
    if (config->codeUrls.empty() && !LuaLoader::HasManifestCodeFunc() && !LuaLoader::HasManifestCodeFuncEx()) return;
    std::lock_guard lock(g_codeMutex);
    for (auto it = g_codeRequests.begin(); it != g_codeRequests.end();) {
        if (it->second.deadline < Clock::now()) it = g_codeRequests.erase(it); else ++it;
    }
    if (g_codeRequests.size() < 128) g_codeRequests[job] = {{app, depot, gid}, Clock::now() + std::chrono::seconds(config->codeTimeoutSec)};
}
std::optional<uint64_t> ManifestFetch::Resolve(uint64_t job) {
    CodeRequest request;
    {
        std::lock_guard lock(g_codeMutex);
        auto it = g_codeRequests.find(job); if (it == g_codeRequests.end()) return std::nullopt;
        request = it->second; g_codeRequests.erase(it);
    }
    if (Clock::now() >= request.deadline) return std::nullopt;
    auto& r = request.r;
    if (!ManifestContext::Eligible(*LuaLoader::GetManifestPolicy(), r)) return std::nullopt;
    uint64_t lua = LuaLoader::HasManifestCodeFuncEx() ? LuaLoader::CallManifestFetchCodeEx(r.appId, r.depotId, r.gid)
                                                   : LuaLoader::CallManifestFetchCode(r.gid);
    if (lua) return lua;
    auto config = Settings::ManifestConfig();
    for (auto url : config->codeUrls) {
        if (Clock::now() >= request.deadline) break;
        for (const auto& [token, replacement] : std::initializer_list<std::pair<std::string, std::string>>{
            {"{appid}", std::to_string(r.appId)}, {"{depotid}", std::to_string(r.depotId)}, {"{gid}", std::to_string(r.gid)}}) {
            size_t p = 0;
            while ((p = url.find(token, p)) != url.npos) { url.replace(p, token.size(), replacement); p += replacement.size(); }
        }
        RuntimeHttp::Options o; o.deadline = request.deadline; o.maxBytes = 65536;
        auto response = RuntimeHttp::Get(url, o);
        if (!response.networkError && response.status == 200) if (auto code = ParseCode(response.body)) return code;
    }
    return std::nullopt;
}
void ManifestFetch::Discard(uint64_t job) { std::lock_guard lock(g_codeMutex); g_codeRequests.erase(job); }
void ManifestFetch::ClearCache() {
    std::lock_guard lock(g_codeMutex); g_codeRequests.clear();
}
