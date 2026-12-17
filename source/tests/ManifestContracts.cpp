// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "runtime/ManifestFetch.h"
#include "runtime/ManifestIdentity.h"
#include "runtime/DepotCachePublisher.h"
#include "runtime/ProviderQuota.h"
#include "runtime/ManifestContext.h"
#include "config/Settings.h"
#include "runtime/HookStatus.h"
#include <chrono>
#include <iostream>
#include <future>
#include <stdexcept>
#include <thread>
#include <vector>
#include <windows.h>
#include <wincrypt.h>
#include <miniz.h>

using namespace ManifestUpdate;
using namespace std::chrono_literals;
namespace {
    void Check(bool v, const char* what) { if (!v) throw std::runtime_error(what); }
    std::string Var(uint64_t value) {
        std::string out;
        do { auto b = static_cast<char>(value & 127); value >>= 7; out.push_back(b | (value ? 128 : 0)); } while (value);
        return out;
    }
    void U32(std::string& out, uint32_t value) { for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>(value >> (8 * i))); }
    void U16(std::string& out, uint16_t value) { out.push_back(static_cast<char>(value)); out.push_back(static_cast<char>(value >> 8)); }
    std::string Manifest(uint32_t depot, uint64_t gid, size_t pad = 0) {
        std::string payload;
        if (pad) { payload = "\x12" + Var(pad); payload.append(pad, 'p'); }
        auto meta = "\x08" + Var(depot) + "\x10" + Var(gid);
        std::string out;
        U32(out, 0x71F617D0); U32(out, static_cast<uint32_t>(payload.size())); out += payload;
        U32(out, 0x1F4812BE); U32(out, static_cast<uint32_t>(meta.size())); out += meta;
        U32(out, 0x1B81B817); U32(out, 0); U32(out, 0x32C415AB); return out;
    }
    std::string Zip(const std::vector<std::pair<std::string, std::string>>& files, bool badCrc = false) {
        std::string out, central;
        for (const auto& [name, bytes] : files) {
            auto offset = static_cast<uint32_t>(out.size()), size = static_cast<uint32_t>(bytes.size());
            auto crc = static_cast<uint32_t>(mz_crc32(0, reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size())) ^ (badCrc ? 1u : 0u);
            U32(out, 0x04034b50); U16(out, 20); U16(out, 0); U16(out, 0); U16(out, 0); U16(out, 0);
            U32(out, crc); U32(out, size); U32(out, size); U16(out, static_cast<uint16_t>(name.size())); U16(out, 0); out += name; out += bytes;
            U32(central, 0x02014b50); U16(central, 20); U16(central, 20); U16(central, 0); U16(central, 0); U16(central, 0); U16(central, 0);
            U32(central, crc); U32(central, size); U32(central, size); U16(central, static_cast<uint16_t>(name.size()));
            U16(central, 0); U16(central, 0); U16(central, 0); U16(central, 0); U32(central, 0); U32(central, offset); central += name;
        }
        auto offset = out.size(); out += central;
        U32(out, 0x06054b50); U16(out, 0); U16(out, 0); U16(out, static_cast<uint16_t>(files.size())); U16(out, static_cast<uint16_t>(files.size()));
        U32(out, static_cast<uint32_t>(central.size())); U32(out, static_cast<uint32_t>(offset)); U16(out, 0); return out;
    }
    RuntimeHttp::Response Response(int status, std::string body = {}) {
        RuntimeHttp::Response r; r.networkError = false; r.status = status; r.body = std::move(body); r.requestSent = true; return r;
    }
    std::shared_ptr<Config> ConfigAt(const std::filesystem::path& root) {
        auto c = std::make_shared<Config>(); c->enabled = true; c->steamRoot = root;
        c->sources = {"luatools"}; c->requestDeadlineSec = 2; c->providerTimeoutSec = 1; c->negativeTtlSec = 1;
        return c;
    }
}

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc > 2 && std::wstring_view(argv[1]) == L"--credentials") {
            auto snapshot = ProviderCredentials::Load(argv[2]);
            Check(snapshot->status == ProviderCredentials::Status::Ready && snapshot->hubcap == "interop-test-key", "Python/C++ DPAPI credential contract");
            std::cout << "Python/C++ credential contract passed\n";
            return 0;
        }
        if (argc > 3 && std::wstring_view(argv[1]) == L"--reserve") {
            std::string account;
            for (auto* p = argv[3]; *p; ++p) account.push_back(static_cast<char>(*p));
            unsigned accepted = 0;
            for (int i = 0; i < 6; ++i) if (ProviderQuota::Reserve(argv[2], account, "single", Clock::now() + 2s).allowed) ++accepted;
            std::cout << accepted << '\n';
            return 0;
        }
        if (argc > 4 && std::wstring_view(argv[1]) == L"--manifest") {
            std::string bytes;
            Check(DepotCachePublisher::Read(argv[2], 67108864, bytes), "read manifest fixture");
            const auto depot = static_cast<uint32_t>(std::stoul(argv[3]));
            const auto gid = std::stoull(argv[4]);
            Check(ManifestIdentity::Matches(bytes, depot, gid), "live manifest identity");
            std::cout << "Live manifest validation passed\n";
            return 0;
        }
        auto root = std::filesystem::path(argc > 1 ? argv[1] : L"manifest-contract-tests") /
            (L"run-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(root);
        constexpr uint32_t depot = 765432;
        constexpr uint64_t gid = 18446744073709551614ull;
        Request request{123456, depot, gid, "public", true};
        const auto bytes = Manifest(depot, gid);
        ManifestIdentity::Identity identity;
        Check(ManifestIdentity::Inspect(bytes, identity) && identity.gid == gid, "full uint64 identity");
        Check(!ManifestIdentity::Matches(bytes, depot + 1, gid), "wrong depot rejected");
        Check(!ManifestIdentity::Matches(bytes, depot, gid - 1), "wrong gid rejected");
        Check(!ManifestIdentity::Inspect(bytes + "x", identity), "trailing bytes rejected");
        for (size_t n = 0; n < bytes.size(); ++n) Check(!ManifestIdentity::Inspect(std::string_view(bytes).substr(0, n), identity), "truncation rejected");
        auto overlong = bytes; overlong[17] = char(0x80); overlong[18] = 0;
        Check(!ManifestIdentity::Inspect(overlong, identity), "malformed metadata rejected");
        const auto large = Manifest(depot, gid, 9u * 1024u * 1024u);
        Check(ManifestIdentity::Matches(large, depot, gid), "manifest above 8 MiB accepted");
        Check(!ManifestIdentity::Matches(large, depot, gid, 8u * 1024u * 1024u), "manifest byte limit");
        std::cout << "identity contracts passed\n";

        const auto filename = std::to_string(depot) + "_" + std::to_string(gid) + ".manifest";
        std::string extracted;
        Check(ManifestProviders::ExtractExact(Zip({{filename, bytes}}), request, 67108864, extracted) && extracted == bytes, "ZIP exact extraction");
        Check(!ManifestProviders::ExtractExact(Zip({{"../" + filename, bytes}}), request, 67108864, extracted), "ZIP traversal rejected");
        Check(!ManifestProviders::ExtractExact(Zip({{filename, bytes}, {"dir/" + filename, bytes}}), request, 67108864, extracted), "ZIP duplicate basename rejected");
        Check(!ManifestProviders::ExtractExact(Zip({{filename, bytes}}, true), request, 67108864, extracted), "ZIP CRC rejected");
        auto stale = Zip({{std::to_string(depot) + "_1.manifest", Manifest(depot, 1)}});
        Check(!ManifestProviders::ExtractExact(stale, request, 67108864, extracted), "stale ZIP miss");
        std::cout << "ZIP contracts passed\n";

        auto c = ConfigAt(root / L"\u6d4b\u8bd5-cache");
        auto source = c->steamRoot / L"config/depotcache" / std::filesystem::path(filename);
        Check(DepotCachePublisher::AtomicWrite(source, bytes), "config cache write");
        Check(DepotCachePublisher::FindLocal(*c, request), "config cache promoted");
        auto destination = DepotCachePublisher::Destination(*c, request);
        Check(DepotCachePublisher::Read(destination, c->maxManifestBytes, extracted) && extracted == bytes, "root cache published");
        Check(DepotCachePublisher::AtomicWrite(destination, "<html>error</html>"), "corrupt fixture");
        Check(DepotCachePublisher::FindLocal(*c, request), "corrupt root recovered");
        std::vector<std::future<bool>> writers;
        for (int i = 0; i < 8; ++i) writers.push_back(std::async(std::launch::async, [&] { return DepotCachePublisher::Publish(*c, request, bytes); }));
        for (auto& writer : writers) Check(writer.get(), "concurrent publication");
        c->backupEnabled = true;
        Check(DepotCachePublisher::Publish(*c, request, bytes), "optional backup published");
        std::filesystem::remove(destination);
        std::atomic_bool restoreStop{false};
        DepotCachePublisher::Restore(*c, restoreStop);
        Check(DepotCachePublisher::Read(destination, c->maxManifestBytes, extracted) && extracted == bytes, "optional backup restored");
        std::cout << "filesystem contracts passed\n";

        c = ConfigAt(root / L"singleflight");
        c->requestDeadlineSec = 5;
        std::atomic_int calls{0};
        ManifestFetch::Acquisition fetch(c, [&](std::string_view, const RuntimeHttp::Options&) {
            ++calls; std::this_thread::sleep_for(150ms); return Response(200, bytes);
        });
        auto start = Clock::now();
        Check(fetch.EnsureAvailable(request, start + 25ms).state == State::Pending, "caller timeout pending");
        Check(Clock::now() - start < 100ms, "caller deadline bounded");
        auto second = std::async(std::launch::async, [&] { return fetch.EnsureAvailable(request, Clock::now() + 3s); });
        auto third = fetch.EnsureAvailable(request, Clock::now() + 3s);
        auto secondResult = second.get();
        if (secondResult.state != State::Ready || third.state != State::Ready || calls != 1)
            std::cerr << "consumer results: " << int(secondResult.state) << '/' << Name(secondResult.reason)
                      << ", " << int(third.state) << '/' << Name(third.reason) << ", calls=" << calls << '\n';
        Check(secondResult.state == State::Ready && third.state == State::Ready && calls == 1, "concurrent consumers join job");
        for (int i = 0; i < 128; ++i) ManifestFetch::RecordHookResult({123456, 100, 1}, {}, 3, 0, 0);
        ManifestFetch::RecordHookResult(request, third, 3, 0, 0);
        auto critical = fetch.DrainHookResults();
        Check(critical.size() == 1 && critical[0].first.depotId == depot && critical[0].second == 3, "recovery result survives full telemetry queue");
        auto readyDisabled = std::make_shared<Config>(*c); readyDisabled->enabled = false;
        fetch.Configure(readyDisabled); fetch.Configure(c);
        std::this_thread::sleep_for(1100ms);
        Check(fetch.EnsureAvailable(request, Clock::now() + 3s).state == State::Ready, "ready job survives disable-enable");
        fetch.Stop();
        std::cout << "deadline and single-flight contracts passed\n";

        auto retainedConfig = ConfigAt(root / L"retained-outcome");
        retainedConfig->sources = {"custom"};
        retainedConfig->archiveUrl = "http://fixture/{depotid}/{gid}";
        ManifestFetch::Acquisition retained(retainedConfig, [&](std::string_view url, const RuntimeHttp::Options&) {
            const auto startId = url.find('/', url.find("://") + 3) + 1;
            const auto endId = url.find('/', startId);
            auto id = static_cast<uint32_t>(std::stoul(std::string(url.substr(startId, endId - startId))));
            return Response(200, Manifest(id, 7));
        });
        auto held = retained.EnsureAvailable({123456, 1, 7}, Clock::now() + 3s);
        Check(held.state == State::Ready && held.hookOutcome, "retained outcome reservation");
        for (uint32_t id = 2; id < 270; ++id)
            Check(retained.EnsureAvailable({123456, id, 7}, Clock::now() + 3s).state == State::Ready, "saturated ready-state admission");
        ManifestFetch::RecordHookResult({123456, 1, 7}, held, 3, 0, 0);
        auto outcomes = retained.DrainHookResults();
        Check(outcomes.size() == 1 && outcomes[0].first.depotId == 1 && outcomes[0].second == 3, "admission cannot evict reserved outcome");
        retained.Stop();

        auto keys = std::make_shared<ProviderCredentials::Snapshot>(); keys->status = ProviderCredentials::Status::Ready; keys->hubcap = "test-only-key"; keys->ryuuPremium = "test-only-key";
        auto cancel = std::make_shared<std::atomic_bool>(false);
        c = ConfigAt(root / L"providers"); c->sources = {"luatools", "hubcap"};
        calls = 0;
        ManifestProviders::Router router([&](std::string_view url, const RuntimeHttp::Options&) {
            ++calls;
            if (url.find("/usage") != url.npos) return Response(200, "{\"single\":{\"remaining\":10},\"steam_service_ready\":true}");
            if (url.find("hubcap") != url.npos) return Response(200, bytes);
            return Response(404);
        });
        auto result = router.Fetch(*c, request, keys, Clock::now() + 2s, cancel);
        Check(result.bytes == bytes && result.provider == "hubcap", "404 reaches Hubcap");
        result = router.Fetch(*c, request, keys, Clock::now() + 2s, cancel);
        Check(result.bytes == bytes && calls == 5, "provider-scoped negative cache");
        c->sources = {"hubcap", "luatools"};
        ManifestProviders::Router unauthorized([&](std::string_view url, const RuntimeHttp::Options&) {
            return url.find("hubcap") != url.npos ? Response(401) : Response(200, bytes);
        });
        Check(unauthorized.Fetch(*c, request, keys, Clock::now() + 2s, cancel).bytes == bytes, "401 reaches alternative");
        c->sources = {"depotbox"};
        Check(router.Fetch(*c, request, keys, Clock::now() + 1s, cancel).reason == Reason::Capability, "DepotBox reports capability gap");

        // Free Sources: the LuaTools archive plus the three credential-free code
        // mirrors behind one source. The chain runs luatools -> manifestdex ->
        // steamrun -> wudrm and stops at the first manifest that verifies.
        {
            const auto cdnZip = Zip({{"z", bytes}});
            auto freeConfig = ConfigAt(root / L"free-sources");
            freeConfig->requestDeadlineSec = 8;
            freeConfig->providerTimeoutSec = 3;
            freeConfig->freeCodeTimeoutSec = 2;
            freeConfig->sources = {"free"};
            struct FreeFixture {
                std::mutex mutex;
                std::vector<std::string> hosts;
                std::vector<std::pair<std::string, std::string>> agents;
                void Add(std::string url, const RuntimeHttp::Options& o) {
                    std::lock_guard lock(mutex);
                    std::string agent;
                    agent.reserve(o.userAgent.size());
                    for (wchar_t c : o.userAgent) agent.push_back(static_cast<char>(c));
                    for (const char* host : {"luastools", "manifestdex", "steam.run", "wudrm", "cdn.example"})
                        if (url.find(host) != std::string::npos) { hosts.push_back(host); agents.emplace_back(host, agent); return; }
                    hosts.push_back("?");
                }
                std::vector<std::string> Hosts() { std::lock_guard lock(mutex); return hosts; }
                std::string AgentFor(const std::string& host) {
                    std::lock_guard lock(mutex);
                    for (const auto& [name, agent] : agents) if (name == host) return agent;
                    return {};
                }
            } fixture;
            ManifestProviders::Router free([&](std::string_view url, const RuntimeHttp::Options& o) {
                fixture.Add(std::string(url), o);
                if (url.find("luastools") != url.npos) return Response(404);
                if (url.find("ContentServerDirectory") != url.npos) {
                    return Response(200, "{\"response\":{\"servers\":[{\"host\":\"cdn.example\",\"https_support\":\"mandatory\"}]}}");
                }
                if (url.find("wudrm") != url.npos) return Response(200, "18446744073709551614");
                if (url.find("manifestdex") != url.npos) return Response(503);
                if (url.find("steam.run") != url.npos) return Response(200, "{\"content\":\"18446744073709551614\"}");
                if (url.find("cdn.example/depot/") != url.npos) {
                    Check(url.find("/5/18446744073709551614") != url.npos, "CDN leg carries the request code");
                    if (!o.cancellation) return Response(500);
                    return Response(200, cdnZip);
                }
                return Response(404);
            });
            auto merged = free.Fetch(*freeConfig, request, keys, Clock::now() + 6s, cancel);
            if (merged.bytes != bytes) std::cerr << "free source outcome: provider=" << merged.provider
                << " reason=" << Name(merged.reason) << " attempted=" << merged.attempted << '\n';
            Check(merged.bytes == bytes, "free sources resolve a verified manifest");
            // luatools misses, manifestdex answers 503, steam.run wins: the
            // chain must stop there and never touch wudrm.
            Check(merged.provider == "free/steamrun", "free sources name the winning route");
            {
                // The directory-service lookup is not a route; compare route
                // order only, and prove wudrm was never reached.
                std::vector<std::string> routes;
                for (const auto& host : fixture.Hosts()) {
                    if (host == "?") continue;
                    if (host == "cdn.example") continue;
                    routes.push_back(host);
                }
                Check(routes == std::vector<std::string>{"luastools", "manifestdex", "steam.run"},
                    "free sources walk luatools -> manifestdex -> steam.run and stop");
                // ManifestDeX 403s anything but its own client string, so the
                // agent per route is part of the contract.
                Check(fixture.AgentFor("manifestdex") == "ManifestDeX/1.0", "ManifestDeX user agent");
                Check(fixture.AgentFor("steam.run") == "Valve/Steam HTTP Client 1.0", "steam.run user agent");
                Check(fixture.AgentFor("cdn.example") == "Valve/Steam HTTP Client 1.0", "CDN user agent");
            }

            // A route that answers with the wrong manifest must not win; the
            // chain keeps walking until the deadline runs out.
            ManifestProviders::Router stale([&](std::string_view url, const RuntimeHttp::Options&) {
                if (url.find("ContentServerDirectory") != url.npos) return Response(200, "{\"servers\":[{\"host\":\"cdn.example\"}]}");
                if (url.find("luastools") != url.npos) return Response(200, Manifest(depot, gid - 1));
                if (url.find("manifestdex") != url.npos) return Response(404);
                if (url.find("steam.run") != url.npos) return Response(404);
                if (url.find("wudrm") != url.npos) return Response(200, "18446744073709551614");
                if (url.find("cdn.example/depot/") != url.npos) return Response(200, Zip({{"z", Manifest(depot, gid - 1)}}));
                return Response(404);
            });
            auto rejected = stale.Fetch(*freeConfig, request, keys, Clock::now() + 3s, cancel);
            Check(rejected.bytes.empty() && rejected.reason == Reason::Missing, "stale free legs are rejected");

            // The archive alone still satisfies a free request when every code
            // mirror is down, and it is always tried first.
            ManifestProviders::Router archiveFirst([&](std::string_view url, const RuntimeHttp::Options& o) {
                fixture.Add(std::string(url), o);
                if (url.find("luastools") != url.npos) return Response(200, bytes);
                return Response(404);
            });
            auto archived = archiveFirst.Fetch(*freeConfig, request, keys, Clock::now() + 3s, cancel);
            Check(archived.bytes == bytes && archived.provider == "free/luatools", "LuaTools answers first");

            freeConfig->sources = {"manifestdex"};
            ManifestProviders::Router single([&](std::string_view url, const RuntimeHttp::Options&) {
                if (url.find("manifestdex") != url.npos) return Response(200, "{\"manifest_request_code\":\"18446744073709551614\"}");
                if (url.find("ContentServerDirectory") != url.npos) return Response(200, "{\"servers\":[{\"host\":\"cdn.example\"}]}");
                if (url.find("cdn.example/depot/") != url.npos) return Response(200, cdnZip);
                return Response(404);
            });
            auto lone = single.Fetch(*freeConfig, request, keys, Clock::now() + 3s, cancel);
            Check(lone.bytes == bytes && lone.provider == "manifestdex", "single free route selectable");
            std::cout << "free source contracts passed\n";
        }
        c->sources = {"hubcap"};
        auto missing = std::make_shared<ProviderCredentials::Snapshot>();
        Check(router.Fetch(*c, request, missing, Clock::now() + 1s, cancel).reason == Reason::CredentialsMissing, "missing key distinct");
        c->sources = {"ryuu"};
        calls = 0;
        auto bundle = Zip({{filename, bytes}, {"765433_2.manifest", Manifest(765433, 2)}});
        ManifestProviders::Router bundles([&](std::string_view, const RuntimeHttp::Options&) { ++calls; std::this_thread::sleep_for(100ms); return Response(200, bundle); });
        auto first = std::async(std::launch::async, [&] { return bundles.Fetch(*c, request, keys, Clock::now() + 2s, cancel); });
        auto other = bundles.Fetch(*c, {request.appId, 765433, 2, "public", true}, keys, Clock::now() + 2s, cancel);
        Check(first.get().bytes == bytes && !other.bytes.empty() && calls == 1, "app bundle single-flight");
        auto branchConfig = ConfigAt(root / L"branch-completion");
        branchConfig->sources = {"custom", "ryuu"};
        branchConfig->credentialsFile = L"credentials.dat";
        std::string credentialText = "schema_version = 1\nryuu_premium_key = \"test-only-key\"\n";
        DATA_BLOB credentialIn{static_cast<DWORD>(credentialText.size()), reinterpret_cast<BYTE*>(credentialText.data())}, credentialOut{};
        Check(CryptProtectData(&credentialIn, L"contract", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &credentialOut), "test credential encryption");
        Check(DepotCachePublisher::AtomicWrite(branchConfig->steamRoot / branchConfig->credentialsFile,
            std::string_view(reinterpret_cast<char*>(credentialOut.pbData), credentialOut.cbData)), "test credential file");
        LocalFree(credentialOut.pbData);
        // The first attempt has no verified branch. A concurrent consumer
        // completes context while transport owns the active request.
        std::promise<void> running, release;
        auto releaseFuture = release.get_future().share();
        std::atomic_int branchCalls{0};
        ManifestFetch::Acquisition context(branchConfig, [&](std::string_view url, const RuntimeHttp::Options&) {
            if (++branchCalls == 1) { running.set_value(); releaseFuture.wait(); return Response(404); }
            Check(url.find("generator.ryuu.lol") != url.npos, "context continuation reaches Ryuu");
            return Response(200, bundle);
        });
        auto unverified = request; unverified.branchVerified = false;
        context.EnsureAvailable(unverified, Clock::now());
        running.get_future().wait();
        context.EnsureAvailable(request, Clock::now());
        release.set_value();
        std::this_thread::sleep_for(1100ms);
        Check(context.EnsureAvailable(request, Clock::now() + 1500ms).state == State::Ready, "branch context retained for retry");
        context.Stop();
        std::cout << "provider routing contracts passed\n";

        const auto account = ProviderCredentials::AccountId("hubcap", "quota-fixture");
        Check(ProviderQuota::Observe(root, account, "single", 3, 0,
            ProviderQuota::Sequence(root, account, "single", Clock::now() + 1s), Clock::now() + 1s), "quota observation");
        std::atomic_int accepted{0};
        writers.clear();
        for (int i = 0; i < 12; ++i) writers.push_back(std::async(std::launch::async, [&] {
            if (ProviderQuota::Reserve(root, account, "single", Clock::now() + 2s).allowed) ++accepted; return true;
        }));
        for (auto& writer : writers) writer.get();
        Check(accepted == 3, "OS quota lock prevents oversubscription");
        ProviderQuota::RefundUnsent(root, account, "single", 1, Clock::now() + 1s);
        Check(ProviderQuota::Reserve(root, account, "single", Clock::now() + 1s).allowed, "definitely-unsent refund");
        const auto pendingAccount = ProviderCredentials::AccountId("hubcap", "pending-quota-fixture");
        Check(ProviderQuota::Observe(root, pendingAccount, "single", 1, 0, 0, Clock::now() + 1s), "pending quota initialization");
        auto pending = ProviderQuota::Reserve(root, pendingAccount, "single", Clock::now() + 1s);
        Check(pending.allowed, "pending quota reservation");
        auto beforeProbe = ProviderQuota::Sequence(root, pendingAccount, "single", Clock::now() + 1s);
        Check(ProviderQuota::Observe(root, pendingAccount, "single", 1, 0, beforeProbe, Clock::now() + 1s), "pending usage probe");
        Check(!ProviderQuota::Reserve(root, pendingAccount, "single", Clock::now() + 1s).allowed, "usage probe cannot release pending charge");
        ProviderQuota::Complete(root, pendingAccount, "single", pending.sequence, Clock::now() + 1s);
        beforeProbe = ProviderQuota::Sequence(root, pendingAccount, "single", Clock::now() + 1s);
        Check(ProviderQuota::Observe(root, pendingAccount, "single", 1, 0, beforeProbe, Clock::now() + 1s), "completed usage probe");
        Check(ProviderQuota::Reserve(root, pendingAccount, "single", Clock::now() + 1s).allowed, "completed charge reconciles");
        const auto orderedAccount = ProviderCredentials::AccountId("hubcap", "out-of-order-fixture");
        Check(ProviderQuota::Observe(root, orderedAccount, "single", 1, 0, 0, Clock::now() + 1s), "probe order initialization");
        auto older = ProviderQuota::Sequence(root, orderedAccount, "single", Clock::now() + 1s);
        auto spent = ProviderQuota::Reserve(root, orderedAccount, "single", Clock::now() + 1s);
        Check(spent.allowed, "probe order reservation");
        ProviderQuota::Complete(root, orderedAccount, "single", spent.sequence, Clock::now() + 1s);
        auto newer = ProviderQuota::Sequence(root, orderedAccount, "single", Clock::now() + 1s);
        Check(ProviderQuota::Observe(root, orderedAccount, "single", 0, 0, newer, Clock::now() + 1s), "newer observation");
        Check(!ProviderQuota::Observe(root, orderedAccount, "single", 1, 0, older, Clock::now() + 1s), "older observation rejected");
        Check(!ProviderQuota::Reserve(root, orderedAccount, "single", Clock::now() + 1s).allowed, "stale probe cannot restore spent budget");
        {
            auto lockPath = root / L"lumacore/state/provider_usage.lock";
            HANDLE held = CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            OVERLAPPED ov{};
            Check(held != INVALID_HANDLE_VALUE && LockFileEx(held, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &ov), "quota lock fixture");
            auto stopped = std::make_shared<std::atomic_bool>(false);
            auto waiting = std::async(std::launch::async, [&] { return ProviderQuota::Reserve(root, pendingAccount, "single", Clock::now() + 10s, stopped); });
            std::this_thread::sleep_for(20ms); stopped->store(true);
            Check(waiting.wait_for(200ms) == std::future_status::ready && !waiting.get().allowed, "quota lock cancellation bounded");
            UnlockFileEx(held, 0, 1, 0, &ov); CloseHandle(held);
        }
        LuaLoader::ManifestPolicy policy; policy.trackedApps.insert(request.appId); policy.depots.insert(request.depotId);
        Check(ManifestContext::Eligible(policy, request), "managed request eligible");
        policy.steamProvided.insert(request.appId);
        Check(!ManifestContext::Eligible(policy, request), "owned app with distinct depot excluded");
        policy.steamProvided.clear(); policy.steamProvided.insert(123457);
        const ManifestContext::Depot shared{request.depotId, 123457, 0};
        ManifestContext::Observe(request.appId, {}, std::span(&shared, 1));
        Check(!ManifestContext::Eligible(policy, request), "Steam-provided shared parent excluded");
        Check(!ManifestContext::RejectEmptyPrimary(100, true, true, true), "genuine depotless allowed");
        Check(!ManifestContext::RejectEmptyPrimary(100, true, true, false), "primary observed");
        Check(ManifestContext::RejectEmptyPrimary(100, true, true, true), "transient empty primary rejected");
        Check(!ManifestContext::RejectEmptyPrimary(100, true, true, false), "restored primary allowed");
        std::cout << "quota and policy contracts passed\n";

        c = ConfigAt(root / L"cancel");
        c->requestDeadlineSec = 30;
        c->providerTimeoutSec = 30;
        std::atomic_int started{0};
        ManifestFetch::Acquisition slow(c, [&](std::string_view, const RuntimeHttp::Options& o) {
            ++started; while (!o.cancellation->load() && Clock::now() < o.deadline) std::this_thread::sleep_for(5ms);
            RuntimeHttp::Response r; r.timedOut = true; r.requestSent = true; return r;
        });
        for (uint32_t i = 1; i < 69; ++i) slow.EnsureAvailable({123456, i, 1}, Clock::now() + 20ms);
        Check(slow.EnsureAvailable({123456, 1000, 1}, Clock::now() + 100ms).reason == Reason::Saturated, "bounded queue saturation");
        start = Clock::now(); slow.Stop();
        Check(Clock::now() - start < 1s, "owned workers cancelled and joined");
        Check(slow.EnsureAvailable(request, Clock::now()).reason == Reason::Stopped, "stopped acquisition rejects work");
        auto toggleConfig = ConfigAt(root / L"toggle");
        std::atomic_int toggleCalls{0};
        std::promise<void> toggleRunning, toggleRelease;
        auto toggleReleased = toggleRelease.get_future().share();
        ManifestFetch::Acquisition toggle(toggleConfig, [&](std::string_view, const RuntimeHttp::Options& o) {
            if (++toggleCalls == 1) {
                toggleRunning.set_value(); toggleReleased.wait();
                RuntimeHttp::Response r; r.cancelled = true; return r;
            }
            return Response(200, bytes);
        });
        toggle.EnsureAvailable(request, Clock::now());
        toggleRunning.get_future().wait();
        auto disabled = std::make_shared<Config>(*toggleConfig); disabled->enabled = false; disabled->revision = 1;
        auto reenabled = std::make_shared<Config>(*toggleConfig); reenabled->revision = 2;
        toggle.Configure(disabled); toggle.Configure(reenabled); toggleRelease.set_value();
        std::this_thread::sleep_for(1100ms);
        Check(toggle.EnsureAvailable(request, Clock::now() + 1s).state == State::Ready, "disable-enable restarts cancelled job");
        toggle.Stop();
        std::cout << "shutdown and saturation contracts passed\n";
        if (argc > 2) {
            RuntimeHttp::Options o; o.deadline = Clock::now() + 150ms;
            start = Clock::now();
            auto response = RuntimeHttp::Get("http://127.0.0.1:18765/trickle", o);
            Check(response.networkError && response.timedOut && Clock::now() - start < 700ms, "HTTP trickle wall deadline");
            o = {}; o.maxBytes = 10;
            Check(RuntimeHttp::Get("http://127.0.0.1:18765/large", o).tooLarge, "HTTP size cap");
            o = {};
            response = RuntimeHttp::Get("http://127.0.0.1:18765/cross-origin", o);
            Check(response.networkError && response.diagnostic == "cross-origin-redirect", "cross origin redirect rejected");
            std::cout << "HTTP contracts passed\n";
        }
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
