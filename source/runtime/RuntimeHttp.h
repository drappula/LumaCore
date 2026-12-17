// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#pragma once
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace RuntimeHttp {
    enum class Redirects { None, SameOrigin };
    struct Options {
        std::vector<std::pair<std::string, std::string>> headers;
        std::chrono::steady_clock::time_point deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(12);
        std::shared_ptr<std::atomic_bool> cancellation;
        size_t maxBytes = 8u * 1024u * 1024u;
        Redirects redirects = Redirects::SameOrigin;
        bool credentials = false;
        std::wstring userAgent = L"LumaCore-RuntimeHttp/1.0";
    };
    struct Response {
        bool networkError = true;
        int status = 0;
        std::string body;
        std::string diagnostic;
        std::map<std::string, std::string> headers;
        bool requestSent = false;
        bool timedOut = false;
        bool cancelled = false;
        bool tooLarge = false;
    };
    Response Request(std::string_view method, std::string_view url,
                     std::string_view body, const Options& options);
    Response Get(std::string_view url, const Options& options);
    Response Get(std::string_view url,
                 std::wstring_view userAgent = L"LumaCore-RuntimeHttp/1.0");
    Response Post(std::string_view url, std::string_view body,
                  const std::vector<std::string>& extraHeaders = {});
}
