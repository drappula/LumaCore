// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "RuntimeHttp.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <windows.h>
#include <winhttp.h>

namespace {
    using Clock = std::chrono::steady_clock;
    std::wstring Wide(std::string_view s) {
        if (s.size() > 32768) return {};
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (n <= 0) return {};
        std::wstring out(n, L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), out.data(), n);
        return out;
    }
    std::string Narrow(std::wstring_view s) {
        int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
        std::string out(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
        return out;
    }
    std::string Lower(std::string s) {
        for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }
    bool HeaderValue(std::string_view s) {
        return s.size() <= 8192 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return c >= 32 && c != 127; });
    }
    struct Url {
        std::wstring host, path;
        INTERNET_PORT port = 0;
        bool https = false;
    };
    bool Parse(std::string_view raw, Url& u) {
        auto w = Wide(raw);
        if (w.empty()) return false;
        URL_COMPONENTS c{};
        c.dwStructSize = sizeof(c);
        c.dwHostNameLength = c.dwUrlPathLength = c.dwExtraInfoLength =
            c.dwUserNameLength = c.dwPasswordLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(w.c_str(), 0, 0, &c) || c.dwUserNameLength || c.dwPasswordLength
            || (c.nScheme != INTERNET_SCHEME_HTTPS && c.nScheme != INTERNET_SCHEME_HTTP)) return false;
        u.host.assign(c.lpszHostName, c.dwHostNameLength);
        u.path.assign(c.lpszUrlPath, c.dwUrlPathLength);
        if (c.dwExtraInfoLength) u.path.append(c.lpszExtraInfo, c.dwExtraInfoLength);
        if (u.path.empty()) u.path = L"/";
        u.port = c.nPort;
        u.https = c.nScheme == INTERNET_SCHEME_HTTPS;
        return !u.host.empty() && u.path.find(L'#') == std::wstring::npos;
    }
    struct Handle {
        HINTERNET h;
        explicit Handle(HINTERNET v) : h(v) {}
        ~Handle() { if (h) WinHttpCloseHandle(h); }
        Handle(const Handle&) = delete;
        operator HINTERNET() const { return h; }
    };
    struct Async {
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HANDLE closed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::atomic<DWORD> status{0}, error{0}, count{0};
        HINTERNET request = nullptr;
        bool callbackInstalled = false;
        ~Async() {
            if (request) {
                WinHttpCloseHandle(request);
                // WinHTTP owns callbacks until HANDLE_CLOSING. Their context and
                // the read buffer must outlive that final callback.
                if (callbackInstalled) WaitForSingleObject(closed, INFINITE);
            }
            if (event) CloseHandle(event);
            if (closed) CloseHandle(closed);
        }
        static void CALLBACK Callback(HINTERNET, DWORD_PTR context, DWORD status, void* info, DWORD length) {
            auto* s = reinterpret_cast<Async*>(context);
            if (!s) return;
            if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) { SetEvent(s->closed); return; }
            if (status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR)
                s->error = static_cast<WINHTTP_ASYNC_RESULT*>(info)->dwError;
            else if (status == WINHTTP_CALLBACK_STATUS_READ_COMPLETE) s->count = length;
            else if (status != WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE
                && status != WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE) return;
            s->status = status;
            SetEvent(s->event);
        }
        bool Wait(const RuntimeHttp::Options& o, RuntimeHttp::Response& r) {
            for (;;) {
                if (o.cancellation && o.cancellation->load()) {
                    r.cancelled = true; r.diagnostic = "cancelled"; return false;
                }
                auto left = std::chrono::duration_cast<std::chrono::milliseconds>(o.deadline - Clock::now()).count();
                if (left <= 0) { r.timedOut = true; r.diagnostic = "deadline"; return false; }
                DWORD wait = WaitForSingleObject(event, static_cast<DWORD>((std::min)(left, int64_t(20))));
                if (wait == WAIT_OBJECT_0) {
                    if (status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) {
                        r.diagnostic = "transport-error-" + std::to_string(error.load()); return false;
                    }
                    return true;
                }
                if (wait != WAIT_TIMEOUT) { r.diagnostic = "wait-failed"; return false; }
            }
        }
    };
    std::string Query(HINTERNET req, DWORD query) {
        DWORD size = 0;
        WinHttpQueryHeaders(req, query, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &size, WINHTTP_NO_HEADER_INDEX);
        if (!size || size > 65536) return {};
        std::wstring out(size / sizeof(wchar_t), L'\0');
        if (!WinHttpQueryHeaders(req, query, WINHTTP_HEADER_NAME_BY_INDEX, out.data(), &size, WINHTTP_NO_HEADER_INDEX)) return {};
        out.resize(size / sizeof(wchar_t));
        while (!out.empty() && !out.back()) out.pop_back();
        return Narrow(out);
    }
    RuntimeHttp::Response Once(std::string_view method, const Url& u, std::string_view body,
                               const RuntimeHttp::Options& o) {
        RuntimeHttp::Response r;
        if (!o.maxBytes || o.maxBytes > 256u * 1024u * 1024u || body.size() > 8u * 1024u * 1024u) {
            r.diagnostic = "invalid-limit"; return r;
        }
        if (o.credentials && !u.https) { r.diagnostic = "credentials-require-https"; return r; }
        std::wstring headers = L"Accept-Encoding: identity\r\n";
        struct WipeHeaders {
            std::wstring& value;
            ~WipeHeaders() { if (!value.empty()) SecureZeroMemory(value.data(), value.size() * sizeof(wchar_t)); }
        } wipeHeaders{headers};
        for (const auto& [name, value] : o.headers) {
            if (name.empty() || !HeaderValue(value) || !std::all_of(name.begin(), name.end(), [](unsigned char c) {
                return std::isalnum(c) || c == '-';
            })) { r.diagnostic = "invalid-header"; return r; }
            headers += Wide(name + ": " + value + "\r\n");
        }
        Handle session(WinHttpOpen(o.userAgent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
        if (!session.h) { r.diagnostic = "session-failed"; return r; }
        WinHttpSetTimeouts(session, 12000, 12000, 12000, 12000);
        Handle conn(WinHttpConnect(session, u.host.c_str(), u.port, 0));
        if (!conn.h) { r.diagnostic = "connect-failed"; return r; }
        std::array<char, 32768> buffer{};
        Async a;
        auto verb = Wide(method);
        a.request = WinHttpOpenRequest(conn, verb.c_str(), u.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES, u.https ? WINHTTP_FLAG_SECURE : 0);
        if (!a.request || !a.event || !a.closed) { r.diagnostic = "request-failed"; return r; }
        DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        DWORD_PTR context = reinterpret_cast<DWORD_PTR>(&a);
        if (!WinHttpSetOption(a.request, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects))
            || !WinHttpSetOption(a.request, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context))) {
            r.diagnostic = "request-options-failed"; return r;
        }
        a.callbackInstalled = WinHttpSetStatusCallback(a.request, Async::Callback,
            WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0) != WINHTTP_INVALID_STATUS_CALLBACK;
        if (!a.callbackInstalled) { r.diagnostic = "callback-failed"; return r; }
        if (Clock::now() >= o.deadline || (o.cancellation && o.cancellation->load())) {
            r.timedOut = Clock::now() >= o.deadline;
            r.cancelled = !r.timedOut; r.diagnostic = "cancelled-before-send"; return r;
        }
        // Once SendRequest is entered a failure may still have spent quota.
        r.requestSent = true;
        if (!WinHttpSendRequest(a.request, headers.c_str(), static_cast<DWORD>(headers.size()),
                               body.empty() ? nullptr : const_cast<char*>(body.data()),
                               static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), context)
            || !a.Wait(o, r) || !WinHttpReceiveResponse(a.request, nullptr) || !a.Wait(o, r)) {
            if (r.diagnostic.empty()) r.diagnostic = "send-receive-failed";
            return r;
        }
        DWORD status = 0, size = sizeof(status);
        if (!WinHttpQueryHeaders(a.request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) return r;
        r.status = static_cast<int>(status);
        auto rawHeaders = Query(a.request, WINHTTP_QUERY_RAW_HEADERS_CRLF);
        size_t p = rawHeaders.find("\r\n");
        while (p != std::string::npos) {
            size_t next = rawHeaders.find("\r\n", p + 2);
            auto line = rawHeaders.substr(p + 2, next == std::string::npos ? next : next - p - 2);
            auto colon = line.find(':');
            if (colon != std::string::npos) {
                auto v = line.substr(colon + 1);
                v.erase(0, v.find_first_not_of(" \t"));
                r.headers[Lower(line.substr(0, colon))] = std::move(v);
            }
            p = next;
        }
        if (auto it = r.headers.find("content-encoding"); it != r.headers.end() && Lower(it->second) != "identity") {
            r.diagnostic = "unsupported-content-encoding"; return r;
        }
        uint64_t expected = UINT64_MAX;
        if (auto it = r.headers.find("content-length"); it != r.headers.end()) {
            auto [end, error] = std::from_chars(it->second.data(), it->second.data() + it->second.size(), expected);
            if (error != std::errc{} || end != it->second.data() + it->second.size()) {
                r.diagnostic = "invalid-content-length"; return r;
            }
            if (expected > o.maxBytes) { r.tooLarge = true; r.diagnostic = "body-limit"; return r; }
        }
        for (;;) {
            if (!WinHttpReadData(a.request, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr) || !a.Wait(o, r)) {
                r.body.clear(); if (r.diagnostic.empty()) r.diagnostic = "read-failed"; return r;
            }
            auto got = a.count.load();
            if (!got) break;
            if (got > o.maxBytes - r.body.size()) {
                r.tooLarge = true; r.body.clear(); r.diagnostic = "body-limit"; return r;
            }
            r.body.append(buffer.data(), got);
        }
        if (expected != UINT64_MAX && expected != r.body.size()) {
            r.body.clear(); r.diagnostic = "incomplete-transfer"; return r;
        }
        r.networkError = false;
        return r;
    }
}

RuntimeHttp::Response RuntimeHttp::Request(std::string_view method, std::string_view url,
                                          std::string_view body, const Options& o) {
    Url first, current;
    Response r;
    if ((method != "GET" && method != "POST") || !Parse(url, first)) { r.diagnostic = "invalid-url-method"; return r; }
    current = first;
    bool anySent = false;
    for (unsigned hop = 0; hop < 4; ++hop) {
        r = Once(method, current, body, o);
        anySent = anySent || r.requestSent;
        r.requestSent = anySent;
        if (r.networkError || (r.status != 301 && r.status != 302 && r.status != 303 && r.status != 307 && r.status != 308)) return r;
        if (o.redirects == Redirects::None || method != "GET") return r;
        auto location = r.headers.find("location");
        if (location == r.headers.end()) return r;
        auto next = location->second;
        if (next.starts_with('/') && !next.starts_with("//")) {
            current.path = Wide(next);
            if (current.path.empty()) break;
        } else {
            Url parsed;
            if (!Parse(next, parsed) || parsed.https != first.https || parsed.port != first.port
                || _wcsicmp(parsed.host.c_str(), first.host.c_str())) {
                r.networkError = true; r.body.clear(); r.diagnostic = "cross-origin-redirect"; return r;
            }
            current = std::move(parsed);
        }
    }
    r.networkError = true; r.body.clear(); r.diagnostic = "redirect-limit"; return r;
}
RuntimeHttp::Response RuntimeHttp::Get(std::string_view url, const Options& options) {
    return Request("GET", url, {}, options);
}
RuntimeHttp::Response RuntimeHttp::Get(std::string_view url, std::wstring_view agent) {
    Options o; o.userAgent = agent; return Get(url, o);
}
RuntimeHttp::Response RuntimeHttp::Post(std::string_view url, std::string_view body, const std::vector<std::string>& extra) {
    Options o;
    for (const auto& h : extra) {
        auto colon = h.find(':');
        if (colon == std::string::npos) { Response r; r.diagnostic = "invalid-header"; return r; }
        o.headers.emplace_back(h.substr(0, colon), h.substr(colon + 1));
    }
    return Request("POST", url, body, o);
}
