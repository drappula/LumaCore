// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "ManifestProviders.h"
#include "ManifestIdentity.h"
#include "ProviderQuota.h"
#include "Logger.h"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <tuple>
#include <miniz.h>
#include <nlohmann/json.hpp>
#include <windows.h>
#include <winhttp.h>

namespace {
    using namespace ManifestUpdate;
    int64_t Epoch() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
    std::string Encode(std::string_view value) {
        const char hex[] = "0123456789ABCDEF";
        std::string out;
        for (unsigned char c : value) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out.push_back(c);
            else { out.push_back('%'); out.push_back(hex[c >> 4]); out.push_back(hex[c & 15]); }
        }
        return out;
    }
    std::string Expand(std::string value, const Request& r) {
        for (const auto& [token, replacement] : std::initializer_list<std::pair<std::string, std::string>>{
            {"{appid}", std::to_string(r.appId)}, {"{depotid}", std::to_string(r.depotId)}, {"{gid}", std::to_string(r.gid)}}) {
            size_t p = 0;
            while ((p = value.find(token, p)) != std::string::npos) { value.replace(p, token.size(), replacement); p += replacement.size(); }
        }
        return value;
    }
    int64_t RetryEpoch(const RuntimeHttp::Response& r) {
        auto it = r.headers.find("retry-after");
        if (it == r.headers.end()) return Epoch() + 60;
        uint64_t seconds = 0;
        auto [end, error] = std::from_chars(it->second.data(), it->second.data() + it->second.size(), seconds);
        if (error == std::errc{} && end == it->second.data() + it->second.size())
            return Epoch() + static_cast<int64_t>((std::min)(seconds, uint64_t(604800)));
        std::wstring date(it->second.begin(), it->second.end());
        SYSTEMTIME st{}; FILETIME ft{};
        if (WinHttpTimeToSystemTime(date.c_str(), &st) && SystemTimeToFileTime(&st, &ft)) {
            ULARGE_INTEGER n{}; n.LowPart = ft.dwLowDateTime; n.HighPart = ft.dwHighDateTime;
            return (std::max)(Epoch(), static_cast<int64_t>(n.QuadPart / 10000000) - 11644473600LL);
        }
        return Epoch() + 60;
    }
    int64_t ResetEpoch(const nlohmann::json& bucket) {
        for (const char* field : {"reset_epoch", "reset_at", "reset_timestamp"}) {
            auto it = bucket.find(field);
            if (it != bucket.end() && it->is_number_integer()) return it->get<int64_t>();
        }
        if (auto it = bucket.find("reset_in_seconds"); it != bucket.end() && it->is_number_integer())
            return Epoch() + (std::max)(int64_t(0), it->get<int64_t>());
        return 0;
    }
    bool SafeName(std::string_view name) {
        if (name.empty() || name.size() > 1024 || name.front() == '/' || name.find('\\') != name.npos
            || name.find(':') != name.npos || name.find('\0') != name.npos) return false;
        size_t p = 0;
        while (p < name.size()) {
            auto end = name.find('/', p);
            auto part = name.substr(p, end == name.npos ? name.size() - p : end - p);
            if (part == ".." || part == "." || part.empty() || part.back() == '.' || part.back() == ' ') return false;
            if (end == name.npos) break;
            p = end + 1;
        }
        return true;
    }
    std::string Replace(std::string value, std::string_view token, std::string_view replacement) {
        for (size_t p = 0; (p = value.find(token, p)) != std::string::npos; p += replacement.size())
            value.replace(p, token.size(), replacement);
        return value;
    }
    std::string Fill(std::string value, const Request& r) {
        value = Replace(std::move(value), "{appid}", std::to_string(r.appId));
        value = Replace(std::move(value), "{depotid}", std::to_string(r.depotId));
        return Replace(std::move(value), "{gid}", std::to_string(r.gid));
    }
    // Request-code mirrors answer either a bare decimal uint64 or a JSON object
    // with the code as a string or number (wudrm is plain; steam.run uses
    // "content"; ManifestDeX and friends vary), or a JSON scalar.
    std::optional<uint64_t> ParseRequestCode(std::string_view body) {
        auto trim = [](std::string_view v) {
            while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.remove_prefix(1);
            while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.remove_suffix(1);
            return v;
        };
        auto decimal = [](std::string_view v) -> std::optional<uint64_t> {
            uint64_t code = 0;
            auto [end, error] = std::from_chars(v.data(), v.data() + v.size(), code);
            if (error != std::errc{} || end != v.data() + v.size() || !code) return std::nullopt;
            return code;
        };
        body = trim(body);
        if (body.empty() || body.size() > 65536 || body.front() == '<') return std::nullopt;
        if (auto plain = decimal(body)) return plain;
        auto json = nlohmann::json::parse(body, nullptr, false);
        if (json.is_string()) return decimal(json.get<std::string>());
        if (json.is_number_unsigned()) return json.get<uint64_t>() ? std::optional<uint64_t>(json.get<uint64_t>()) : std::nullopt;
        if (!json.is_object()) return std::nullopt;
        for (const char* key : {"manifest_request_code", "content", "code", "mrc", "manifest_code",
                                "manifestRequestCode", "data", "result"}) {
            auto it = json.find(key);
            if (it == json.end()) continue;
            if (it->is_number_unsigned()) return it->get<uint64_t>() ? std::optional<uint64_t>(it->get<uint64_t>()) : std::nullopt;
            if (it->is_string()) return decimal(std::string(*it));
        }
        return std::nullopt;
    }
    // The CDN hands back a small ZIP whose single member is the uncompressed
    // Valve manifest. Filenames inside it may be encrypted; that is fine, the
    // identity metadata is plaintext and Steam owns the depot key.
    bool UnpackCdn(std::string_view bytes, const Request& r, size_t cap, std::string& out) {
        out.clear();
        if (bytes.size() < 22 || bytes.size() > 128u * 1024u * 1024u) return false;
        mz_zip_archive zip{};
        if (!mz_zip_reader_init_mem(&zip, bytes.data(), bytes.size(), 0)) return false;
        struct End { mz_zip_archive* zip; ~End() { mz_zip_reader_end(zip); } } end{&zip};
        const auto count = mz_zip_reader_get_num_files(&zip);
        if (count == 0 || count > 8) return false;
        int selected = -1;
        for (mz_uint i = 0; i < count; ++i) {
            mz_zip_archive_file_stat s{};
            if (!mz_zip_reader_file_stat(&zip, i, &s) || s.m_is_encrypted || s.m_is_supported == MZ_FALSE) return false;
            if (s.m_is_directory) continue;
            if (selected >= 0 || s.m_uncomp_size > cap || s.m_comp_size > bytes.size()) return false;
            selected = static_cast<int>(i);
        }
        if (selected < 0) return false;
        mz_zip_archive_file_stat info{};
        if (!mz_zip_reader_file_stat(&zip, selected, &info)) return false;
        out.resize(static_cast<size_t>(info.m_uncomp_size));
        if (!mz_zip_reader_extract_to_mem(&zip, selected, out.data(), out.size(), 0)
            || !ManifestIdentity::Matches(out, r.depotId, r.gid, cap)) { out.clear(); return false; }
        return true;
    }
}

bool ManifestProviders::ExtractExact(std::string_view bytes, const ManifestUpdate::Request& r, size_t cap, std::string& out) {
    out.clear();
    if (bytes.size() < 22 || bytes.size() > 128u * 1024u * 1024u) return false;
    auto little = [&](size_t at, unsigned n) {
        uint32_t value = 0;
        for (unsigned i = 0; i < n; ++i) value |= uint32_t(static_cast<unsigned char>(bytes[at + i])) << (8 * i);
        return value;
    };
    bool directoryBounded = false;
    const size_t lower = bytes.size() > 65557 ? bytes.size() - 65557 : 0;
    for (size_t pos = bytes.size() - 22;; --pos) {
        if (little(pos, 4) == 0x06054b50 && pos + 22 + little(pos + 20, 2) == bytes.size()) {
            const auto count = little(pos + 10, 2), size = little(pos + 12, 4), offset = little(pos + 16, 4);
            directoryBounded = count > 0 && count <= 4096 && little(pos + 8, 2) == count
                && little(pos + 4, 4) == 0 && size <= 8u * 1024u * 1024u
                && uint64_t(offset) + size <= pos;
            break;
        }
        if (pos == lower) break;
    }
    if (!directoryBounded) return false;
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, bytes.data(), bytes.size(), 0)) return false;
    struct End { mz_zip_archive* zip; ~End() { mz_zip_reader_end(zip); } } end{&zip};
    const auto count = mz_zip_reader_get_num_files(&zip);
    if (count == 0 || count > 4096) return false;
    const auto expected = std::to_string(r.depotId) + "_" + std::to_string(r.gid) + ".manifest";
    int selected = -1;
    uint64_t total = 0;
    std::set<std::string> names;
    std::set<std::string> manifestNames;
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat s{};
        if (!mz_zip_reader_file_stat(&zip, i, &s) || s.m_is_encrypted || s.m_is_supported == MZ_FALSE) return false;
        auto len = mz_zip_reader_get_filename(&zip, i, nullptr, 0);
        if (!len || len > 1025) return false;
        std::string name(len, '\0');
        if (mz_zip_reader_get_filename(&zip, i, name.data(), len) != len) return false;
        name.pop_back();
        if (!SafeName(name)) return false;
        std::string folded = name;
        std::transform(folded.begin(), folded.end(), folded.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (!names.insert(folded).second || ((s.m_external_attr >> 16) & 0170000) == 0120000) return false;
        if (s.m_uncomp_size > cap || s.m_comp_size > bytes.size() || s.m_uncomp_size > 256u * 1024u * 1024u - total) return false;
        total += s.m_uncomp_size;
        auto slash = name.rfind('/');
        auto basename = folded.substr(slash == std::string::npos ? 0 : slash + 1);
        if (basename.ends_with(".manifest") && !manifestNames.insert(basename).second) return false;
        if (!s.m_is_directory && name.substr(slash == std::string::npos ? 0 : slash + 1) == expected) {
            if (selected >= 0) return false;
            selected = static_cast<int>(i);
        }
    }
    if (selected < 0) return false;
    mz_zip_archive_file_stat info{};
    if (!mz_zip_reader_file_stat(&zip, selected, &info)) return false;
    out.resize(static_cast<size_t>(info.m_uncomp_size));
    if (!mz_zip_reader_extract_to_mem(&zip, selected, out.data(), out.size(), 0)
        || !ManifestIdentity::Matches(out, r.depotId, r.gid, cap)) { out.clear(); return false; }
    return true;
}

struct ManifestProviders::Router::Impl {
    Transport transport;
    std::mutex mutex;
    std::timed_mutex hubcap;
    struct Cached { Reason reason; Deadline until; int64_t retryEpoch; };
    using Key = std::tuple<std::string, std::string, uint64_t, uint32_t, uint64_t, uint32_t, std::string>;
    std::map<Key, Cached> negatives;
    std::set<std::string> denied;
    std::map<std::string, int64_t> rateLimited;
    struct Bundle {
        std::mutex mutex;
        std::condition_variable cv;
        bool running = true;
        std::shared_ptr<const std::string> bytes;
        RuntimeHttp::Response response;
        Deadline expires{};
    };
    using BundleKey = std::tuple<std::string, uint32_t, std::string, uint64_t>;
    std::map<BundleKey, std::shared_ptr<Bundle>> bundles;
    explicit Impl(Transport t) : transport(std::move(t)) {
        if (!transport) transport = [](std::string_view url, const RuntimeHttp::Options& o) { return RuntimeHttp::Get(url, o); };
    }
    RuntimeHttp::Response BundleGet(const BundleKey& key, const std::string& url, const RuntimeHttp::Options& o,
                                    std::shared_ptr<const std::string>& body, bool& attempted) {
        std::shared_ptr<Bundle> bundle;
        bool owner = false;
        {
            std::lock_guard lock(mutex);
            for (auto it = bundles.begin(); it != bundles.end();) {
                auto retained = it->second;
                std::lock_guard bl(retained->mutex);
                if (!retained->running && retained->expires <= Clock::now()) it = bundles.erase(it); else ++it;
            }
            auto it = bundles.find(key);
            if (it != bundles.end()) bundle = it->second;
            else if (bundles.size() < 2) { bundle = std::make_shared<Bundle>(); bundles[key] = bundle; owner = true; }
        }
        if (!bundle) { RuntimeHttp::Response r; r.diagnostic = "bundle-saturated"; return r; }
        if (owner) {
            RuntimeHttp::Response response;
            try { response = transport(url, o); }
            catch (...) { response.networkError = true; response.diagnostic = "bundle-transport-failed"; }
            attempted = response.requestSent;
            {
                std::lock_guard lock(bundle->mutex);
                bundle->bytes = std::make_shared<const std::string>(std::move(response.body));
                bundle->response = std::move(response);
                bundle->running = false;
                bundle->expires = Clock::now() + std::chrono::seconds(60);
            }
            bundle->cv.notify_all();
        }
        std::unique_lock lock(bundle->mutex);
        while (bundle->running) {
            if ((o.cancellation && o.cancellation->load()) || Clock::now() >= o.deadline) {
                RuntimeHttp::Response r; r.timedOut = true; r.diagnostic = "bundle-wait-deadline"; return r;
            }
            bundle->cv.wait_until(lock, (std::min)(o.deadline, Clock::now() + std::chrono::milliseconds(20)));
        }
        body = bundle->bytes;
        return bundle->response;
    }

    // ── Free Sources ───────────────────────────────────────────────
    //
    // wudrm, ManifestDeX and steam.run publish credentials-free manifest
    // request codes; the manifest body itself is fetched from the Steam
    // content server the directory service names. LuaTools publishes whole
    // manifests. "free" walks the four routes in order — luatools,
    // manifestdex, steamrun, wudrm — and stops at the first verified manifest.
    struct CdnServer { std::string host, vhost; bool https = true; };
    std::mutex cdnMutex;
    std::vector<CdnServer> cdnServers;
    Deadline cdnExpiry{};

    std::vector<CdnServer> CdnHosts(const ManifestUpdate::Config& c, Deadline deadline,
                                    const std::shared_ptr<std::atomic_bool>& cancel) {
        {
            std::lock_guard lock(cdnMutex);
            if (!cdnServers.empty() && cdnExpiry > Clock::now()) return cdnServers;
        }
        std::vector<CdnServer> found;
        RuntimeHttp::Options options;
        options.deadline = (std::min)(deadline, Clock::now() + std::chrono::seconds(4));
        options.cancellation = cancel;
        options.maxBytes = 1024u * 1024u;
        auto response = transport(c.cdnDirectoryUrl, options);
        if (!response.networkError && response.status == 200) {
            auto json = nlohmann::json::parse(response.body, nullptr, false);
            if (json.is_object()) {
                const nlohmann::json* servers = nullptr;
                if (auto root = json.find("response"); root != json.end() && root->is_object()) {
                    if (auto it = root->find("servers"); it != root->end()) servers = &*it;
                } else if (auto it = json.find("servers"); it != json.end()) servers = &*it;
                if (servers && servers->is_array()) for (const auto& node : *servers) {
                    if (found.size() >= 8 || !node.is_object()) continue;
                    CdnServer server;
                    if (auto h = node.find("host"); h != node.end() && h->is_string()) server.host = h->get<std::string>();
                    if (auto v = node.find("vhost"); v != node.end() && v->is_string()) server.vhost = v->get<std::string>();
                    if (auto s = node.find("https_support"); s != node.end() && s->is_string())
                        server.https = s->get<std::string>() == "mandatory" || s->get<std::string>() == "preferred";
                    if (server.host.empty() || server.host.size() > 253) continue;
                    if (server.vhost.size() > 253) server.vhost.clear();
                    found.push_back(std::move(server));
                }
            }
        }
        if (found.empty()) {
            found.push_back({"client-download.steamcontent.com", {}, true});
            found.push_back({"content1.steampowered.com", {}, true});
            found.push_back({"cdn.steamcontent.com", {}, true});
        }
        std::lock_guard lock(cdnMutex);
        cdnServers = found;
        cdnExpiry = Clock::now() + std::chrono::hours(1);
        return found;
    }

    std::optional<uint64_t> FreeCode(const ManifestUpdate::Config& c, const Request& r, std::string_view provider,
                                     Deadline deadline, const std::shared_ptr<std::atomic_bool>& cancel,
                                     bool& attempted) {
        std::string url = provider == "wudrm" ? c.wudrmUrl
                        : provider == "manifestdex" ? c.manifestdexUrl
                        : c.steamrunUrl;
        url = Fill(std::move(url), r);
        // Each mirror gates on the User-Agent it was built for: ManifestDeX
        // answers only "ManifestDeX/1.0" (anything else gets the Cloudflare
        // interstitial), steam.run and wudrm want Valve's client string or
        // curl's. These defaults are what ASSella ships.
        const std::string& agent = provider == "wudrm" ? c.wudrmUserAgent
                                 : provider == "manifestdex" ? c.manifestdexUserAgent
                                 : c.steamrunUserAgent;
        RuntimeHttp::Options options;
        options.deadline = (std::min)(deadline, Clock::now() + std::chrono::seconds(c.freeCodeTimeoutSec));
        options.maxBytes = 65536;
        options.cancellation = cancel;
        // User-Agent strings are ASCII; widen byte-by-byte (avoids the C4244
        // char->wchar narrowing warning std::wstring(it, it) produces).
        std::wstring agentWide;
        agentWide.reserve(agent.size());
        for (unsigned char c : agent) agentWide.push_back(static_cast<wchar_t>(c));
        options.userAgent = std::move(agentWide);
        auto response = transport(url, options);
        attempted = attempted || response.requestSent;
        if (response.networkError || response.status != 200) return std::nullopt;
        return ParseRequestCode(response.body);
    }

    bool CdnManifest(const ManifestUpdate::Config& c, const Request& r, uint64_t code, Deadline deadline,
                     const std::shared_ptr<std::atomic_bool>& cancel, std::string& out, bool& attempted) {
        auto servers = CdnHosts(c, deadline, cancel);
        size_t tried = 0;
        for (const auto& server : servers) {
            if (tried++ >= 4 || cancel->load() || Clock::now() >= deadline) break;
            auto url = Replace(c.cdnManifestUrl, "{host}", server.host);
            url = Replace(std::move(url), "{code}", std::to_string(code));
            url = Fill(std::move(url), r);
            if (!server.https && url.starts_with("https://")) url = "http://" + url.substr(8);
            RuntimeHttp::Options options;
            options.deadline = (std::min)(deadline, Clock::now() + std::chrono::seconds(c.providerTimeoutSec));
            options.maxBytes = c.maxBundleBytes;
            options.cancellation = cancel;
            options.userAgent = L"Valve/Steam HTTP Client 1.0";
            if (!server.vhost.empty() && server.vhost != server.host) options.headers.emplace_back("Host", server.vhost);
            auto response = transport(url, options);
            attempted = attempted || response.requestSent;
            if (response.networkError || response.status != 200) continue;
            if (ManifestIdentity::Matches(response.body, r.depotId, r.gid, c.maxManifestBytes)) {
                out = std::move(response.body);
                return true;
            }
            if (UnpackCdn(response.body, r, c.maxManifestBytes, out)) return true;
        }
        return false;
    }

    // One free route end to end. Returns true only with a verified manifest.
    bool FreeLeg(const ManifestUpdate::Config& c, const Request& r, std::string_view name, Deadline deadline,
                 const std::shared_ptr<std::atomic_bool>& cancel, std::string& out, Reason& reason, bool& attempted) {
        try {
            if (name == "luatools") {
                RuntimeHttp::Options options;
                options.maxBytes = c.maxManifestBytes;
                options.deadline = (std::min)(deadline, Clock::now() + std::chrono::seconds(c.providerTimeoutSec));
                options.cancellation = cancel;
                options.userAgent = L"LumaCore-FreeSources/1.0";
                auto response = transport(Fill(c.archiveUrl, r), options);
                attempted = attempted || response.requestSent;
                if (response.networkError) { reason = response.timedOut ? Reason::Deadline : Reason::Network; return false; }
                if (response.status == 200 && ManifestIdentity::Matches(response.body, r.depotId, r.gid, c.maxManifestBytes)) {
                    out = std::move(response.body);
                    reason = Reason::None;
                    return true;
                }
                reason = response.status == 200 ? Reason::InvalidContent
                       : response.status == 404 || response.status == 410 ? Reason::Missing : Reason::Network;
                return false;
            }
            auto code = FreeCode(c, r, name, deadline, cancel, attempted);
            if (!code) { reason = Reason::Missing; return false; }
            if (CdnManifest(c, r, *code, deadline, cancel, out, attempted)) { reason = Reason::None; return true; }
            reason = Reason::Missing;
            return false;
        } catch (...) { reason = Reason::Network; return false; }
    }

    static bool Worse(Reason candidate, Reason current) {
        return current == Reason::None || candidate == Reason::Missing;
    }

    Outcome FreeOne(const ManifestUpdate::Config& c, const Request& r, std::string_view name, Deadline deadline,
                    const std::shared_ptr<std::atomic_bool>& cancellation) {
        Outcome outcome;
        std::string bytes; Reason reason = Reason::Network; bool attempted = false;
        try { FreeLeg(c, r, name, deadline, cancellation, bytes, reason, attempted); }
        catch (...) { reason = Reason::Network; }
        outcome.provider = std::string(name);
        outcome.attempted = attempted;
        outcome.bytes = std::move(bytes);
        outcome.reason = !outcome.bytes.empty() ? Reason::None : reason;
        return outcome;
    }

    // "Free Sources" walks the credential-free routes in the documented order
    // and stops at the first manifest that verifies.
    Outcome FreeAll(const ManifestUpdate::Config& c, const Request& r, Deadline deadline,
                    const std::shared_ptr<std::atomic_bool>& cancellation) {
        static constexpr std::string_view kOrder[] = {"luatools", "manifestdex", "steamrun", "wudrm"};
        Outcome final;
        Reason aggregate = Reason::None;
        for (const auto name : kOrder) {
            if (cancellation->load() || Clock::now() >= deadline) {
                if (aggregate == Reason::None) aggregate = Reason::Deadline;
                break;
            }
            Outcome one = FreeOne(c, r, name, deadline, cancellation);
            final.attempted = final.attempted || one.attempted;
            if (!one.bytes.empty()) {
                one.provider = "free/" + std::string(name);
                return one;
            }
            if (Worse(one.reason, aggregate)) aggregate = one.reason;
        }
        final.reason = aggregate == Reason::None ? Reason::Network : aggregate;
        final.provider = "free";
        return final;
    }
};

ManifestProviders::Router::Router(Transport t) : impl(std::make_unique<Impl>(std::move(t))) {}
ManifestProviders::Router::~Router() = default;
void ManifestProviders::Router::Retry(uint32_t depot, uint64_t gid) {
    std::lock_guard lock(impl->mutex);
    for (auto it = impl->negatives.begin(); it != impl->negatives.end();) {
        if ((!depot || std::get<3>(it->first) == depot) && (!gid || std::get<4>(it->first) == gid)) it = impl->negatives.erase(it); else ++it;
    }
    impl->denied.clear();
    impl->rateLimited.clear();
    for (auto it = impl->bundles.begin(); it != impl->bundles.end();) {
        auto retained = it->second;
        std::lock_guard bundleLock(retained->mutex);
        if (!retained->running) it = impl->bundles.erase(it); else ++it;
    }
}
ManifestProviders::Outcome ManifestProviders::Router::Fetch(const Config& c, const Request& r,
    std::shared_ptr<const ProviderCredentials::Snapshot> keys, Deadline deadline,
    const std::shared_ptr<std::atomic_bool>& cancellation) {
    Outcome final;
    for (const auto& provider : c.sources) {
        if (Clock::now() >= deadline || cancellation->load()) { final.reason = Reason::Deadline; break; }
        if (provider == "free") {
            Outcome chain = impl->FreeAll(c, r, deadline, cancellation);
            final.attempted = final.attempted || chain.attempted;
            if (!chain.bytes.empty()) return chain;
            final.reason = chain.reason; final.provider = "free";
            LOG_MANIFESTCH_DEBUG("Manifest provider=free depot={} gid={} reason={}",
                r.depotId, r.gid, Name(chain.reason));
            continue;
        }
        if (provider == "wudrm" || provider == "manifestdex" || provider == "steamrun") {
            Outcome single = impl->FreeOne(c, r, provider, deadline, cancellation);
            final.attempted = final.attempted || single.attempted;
            if (!single.bytes.empty()) return single;
            final.reason = single.reason; final.provider = provider;
            LOG_MANIFESTCH_DEBUG("Manifest provider={} depot={} gid={} reason={}",
                provider, r.depotId, r.gid, Name(single.reason));
            continue;
        }
        Outcome result; result.provider = provider;
        std::string url, secret, account;
        RuntimeHttp::Options options;
        struct WipeRequest {
            RuntimeHttp::Options& options;
            std::string& url;
            std::string& secret;
            ~WipeRequest() {
                for (auto& h : options.headers) if (!h.second.empty()) SecureZeroMemory(h.second.data(), h.second.size());
                if (!secret.empty()) SecureZeroMemory(secret.data(), secret.size());
                if (options.credentials && !url.empty()) SecureZeroMemory(url.data(), url.size());
            }
        } wipeRequest{options, url, secret};
        options.maxBytes = c.maxManifestBytes;
        options.deadline = (std::min)(deadline, Clock::now() + std::chrono::seconds(c.providerTimeoutSec));
        options.cancellation = cancellation;
        const bool isHubcap = provider == "hubcap", isRyuu = provider == "ryuu";
        if (provider == "depotbox") { final.reason = Reason::Capability; final.provider = provider; continue; }
        if (provider == "luatools" || provider == "custom") url = Expand(c.archiveUrl, r);
        else if (isHubcap) { secret = keys->hubcap; url = "https://hubcapmanifest.com/api/v1/generate/manifest?depot_id=" + std::to_string(r.depotId) + "&manifest_id=" + std::to_string(r.gid); }
        else if (isRyuu) {
            if (!r.appId || !r.branchVerified) { final.reason = Reason::BranchUnknown; final.provider = provider; continue; }
            if (c.ryuuCredentialType == "reseller") {
                if (r.branch != "public" && !r.branch.empty()) { final.reason = Reason::Capability; final.provider = provider; continue; }
                secret = keys->ryuuReseller;
                url = "https://generator.ryuu.lol/secure_download?appid=" + std::to_string(r.appId) + "&auth_code=" + Encode(secret);
                options.redirects = RuntimeHttp::Redirects::None;
            } else {
                secret = keys->ryuuPremium;
                url = "https://generator.ryuu.lol/api/download/" + std::to_string(r.appId);
                if (!r.branch.empty() && r.branch != "public") url += "?branch=" + Encode(r.branch);
                options.headers.emplace_back("X-Auth-Key", secret);
            }
            options.maxBytes = c.maxBundleBytes;
        } else { final.reason = Reason::Capability; final.provider = provider; continue; }
        if (isHubcap || isRyuu) {
            if (keys->status != ProviderCredentials::Status::Ready || secret.empty()) {
                final.reason = keys->status == ProviderCredentials::Status::Missing || (keys->status == ProviderCredentials::Status::Ready && secret.empty())
                    ? Reason::CredentialsMissing : Reason::CredentialsInvalid;
                final.provider = provider; continue;
            }
            account = ProviderCredentials::AccountId(provider, secret);
            options.credentials = true;
            if (isHubcap) options.headers.emplace_back("Authorization", "Bearer " + secret);
        }
        if (!secret.empty()) SecureZeroMemory(secret.data(), secret.size());
        const Impl::Key key{provider, account, c.revision, r.depotId, r.gid, r.appId, r.branch};
        {
            std::lock_guard lock(impl->mutex);
            if (impl->denied.contains(account) && !account.empty()) { final.reason = Reason::CredentialsInvalid; final.provider = provider; continue; }
            if (auto limited = impl->rateLimited.find(provider + account); limited != impl->rateLimited.end() && limited->second > Epoch()) {
                final.reason = Reason::Quota; final.provider = provider; final.retryEpoch = limited->second; continue;
            }
            auto it = impl->negatives.find(key);
            if (it != impl->negatives.end() && it->second.until > Clock::now()) {
                final.reason = it->second.reason; final.retryEpoch = it->second.retryEpoch; final.provider = provider; continue;
            }
        }
        std::unique_lock<std::timed_mutex> generation(impl->hubcap, std::defer_lock);
        uint64_t reservationId = 0;
        if (isHubcap) {
            while (!cancellation->load() && Clock::now() < options.deadline
                && !generation.try_lock_for(std::chrono::milliseconds(5))) {}
            if (!generation.owns_lock() || cancellation->load()) { final.reason = Reason::Busy; continue; }
            auto before = ProviderQuota::Sequence(c.steamRoot, account, "single", options.deadline, cancellation);
            auto probeOptions = options;
            probeOptions.deadline = (std::min)(options.deadline, Clock::now() + std::chrono::seconds(2));
            probeOptions.maxBytes = 65536;
            auto usage = impl->transport("https://hubcapmanifest.com/api/v1/generate/usage", probeOptions);
            if (!usage.networkError && usage.status == 429) {
                final.reason = Reason::Quota; final.provider = provider; final.retryEpoch = RetryEpoch(usage);
                ProviderQuota::Observe(c.steamRoot, account, "single", 0, final.retryEpoch, before, options.deadline, cancellation);
                { std::lock_guard lock(impl->mutex); impl->rateLimited[provider + account] = final.retryEpoch; }
                continue;
            }
            if (!usage.networkError && (usage.status == 401 || usage.status == 403)) {
                std::lock_guard lock(impl->mutex); impl->denied.insert(account);
                final.reason = Reason::CredentialsInvalid; final.provider = provider; continue;
            }
            if (!usage.networkError && usage.status == 200) {
                auto json = nlohmann::json::parse(usage.body, nullptr, false);
                if (json.is_object()) {
                    if (json.contains("steam_service_ready") && json["steam_service_ready"] == false) {
                        final.reason = Reason::Busy; final.provider = provider; continue;
                    }
                    const nlohmann::json* bucket = nullptr;
                    if (json.contains("single")) bucket = &json["single"];
                    else if (json.contains("usage") && json["usage"].is_object() && json["usage"].contains("single")) bucket = &json["usage"]["single"];
                    if (bucket && bucket->is_object() && bucket->contains("remaining") && (*bucket)["remaining"].is_number_integer())
                        ProviderQuota::Observe(c.steamRoot, account, "single", (*bucket)["remaining"].get<int64_t>(), ResetEpoch(*bucket), before, options.deadline, cancellation);
                }
            }
            auto reservation = ProviderQuota::Reserve(c.steamRoot, account, "single", options.deadline, cancellation);
            if (!reservation.allowed) { final.reason = Reason::Quota; final.retryEpoch = reservation.retryEpoch; final.provider = provider; continue; }
            reservationId = reservation.sequence;
        }
        RuntimeHttp::Response response;
        std::shared_ptr<const std::string> bundle;
        if (isRyuu) response = impl->BundleGet({account, r.appId, r.branch, c.revision}, url, options, bundle, result.attempted);
        else { response = impl->transport(url, options); result.attempted = response.requestSent; }
        if (options.credentials) {
            for (auto& h : options.headers) if (!h.second.empty()) SecureZeroMemory(h.second.data(), h.second.size());
            SecureZeroMemory(url.data(), url.size());
        }
        if (isHubcap && !response.requestSent) ProviderQuota::RefundUnsent(c.steamRoot, account, "single", reservationId, deadline, cancellation);
        else if (isHubcap && !response.networkError) ProviderQuota::Complete(c.steamRoot, account, "single", reservationId, deadline, cancellation);
        final.attempted = final.attempted || result.attempted;
        int ttl = 30;
        if (response.networkError) result.reason = response.tooLarge ? Reason::InvalidContent : response.timedOut ? Reason::Deadline : Reason::Network;
        else if (response.status == 200) {
            bool valid = isRyuu ? bundle && ExtractExact(*bundle, r, c.maxManifestBytes, result.bytes)
                               : ManifestIdentity::Matches(response.body, r.depotId, r.gid, c.maxManifestBytes);
            if (valid) {
                if (!isRyuu) result.bytes = std::move(response.body);
                result.reason = Reason::None; result.attempted = final.attempted; return result;
            }
            result.reason = isRyuu ? Reason::Missing : Reason::InvalidContent;
            ttl = c.negativeTtlSec;
        } else if (response.status == 401 || response.status == 403) {
            result.reason = Reason::CredentialsInvalid;
            if (!account.empty()) { std::lock_guard lock(impl->mutex); if (impl->denied.size() >= 64) impl->denied.clear(); impl->denied.insert(account); }
        } else if (response.status == 429) {
            result.reason = Reason::Quota; result.retryEpoch = RetryEpoch(response);
            { std::lock_guard lock(impl->mutex); if (impl->rateLimited.size() >= 128) impl->rateLimited.erase(impl->rateLimited.begin()); impl->rateLimited[provider + account] = result.retryEpoch; }
            ttl = static_cast<int>((std::max)(int64_t(1), (std::min)(result.retryEpoch - Epoch(), int64_t(604800))));
            if (isHubcap) ProviderQuota::Observe(c.steamRoot, account, "single", 0, result.retryEpoch,
                ProviderQuota::Sequence(c.steamRoot, account, "single", deadline, cancellation), deadline, cancellation);
        } else if (response.status == 404 || response.status == 410) { result.reason = Reason::Missing; ttl = c.negativeTtlSec; }
        else result.reason = Reason::Network;
        {
            std::lock_guard lock(impl->mutex);
            if (impl->negatives.size() >= 2048) impl->negatives.erase(impl->negatives.begin());
            impl->negatives[key] = {result.reason, Clock::now() + std::chrono::seconds(ttl), result.retryEpoch};
        }
        final.reason = result.reason; final.provider = provider; final.retryEpoch = result.retryEpoch;
        LOG_MANIFESTCH_DEBUG("Manifest provider={} depot={} gid={} reason={} http={} attempted={}",
            provider, r.depotId, r.gid, Name(result.reason), response.status, result.attempted);
    }
    return final;
}
