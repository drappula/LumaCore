// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
//
// Minimal Chrome DevTools Protocol client: enough to push a script into the
// Steam UI. Deliberately tiny — it speaks plain HTTP for /json/list and then a
// bare WebSocket for two fire-and-forget commands, so there is no JSON parser
// and no response handling.

#include "hooks/ui/CefInject.h"

// winsock2.h must precede windows.h: the project headers pull windows.h in,
// and with it winsock.h, which then collides with winsock2's declarations.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "runtime/Logger.h"

#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

namespace {

    bool WsaReady() {
        static std::once_flag once;
        static bool ok = false;
        std::call_once(once, [] {
            WSADATA wsa{};
            ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
        });
        return ok;
    }

    bool ConnectLoopback(SOCKET& out, int port, DWORD timeoutMs) {
        out = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (out == INVALID_SOCKET) return false;
        DWORD tv = timeoutMs;
        setsockopt(out, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
        setsockopt(out, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<u_short>(port));
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        if (connect(out, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            closesocket(out);
            out = INVALID_SOCKET;
            return false;
        }
        return true;
    }

    std::string RecvUntil(SOCKET s, const char* marker, size_t maxBytes) {
        std::string buf;
        char tmp[2048];
        while (buf.size() < maxBytes) {
            const int n = recv(s, tmp, sizeof(tmp), 0);
            if (n <= 0) break;
            buf.append(tmp, static_cast<size_t>(n));
            if (buf.find(marker) != std::string::npos) break;
        }
        return buf;
    }

    // GET /json/list → raw HTTP response body (headers included; the caller
    // only scans for webSocketDebuggerUrl strings).
    std::string HttpGetTargets(int port) {
        SOCKET s = INVALID_SOCKET;
        if (!ConnectLoopback(s, port, 1500)) return {};
        const std::string req =
            "GET /json/list HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
            "\r\nConnection: close\r\n\r\n";
        send(s, req.data(), static_cast<int>(req.size()), 0);

        std::string resp;
        char tmp[4096];
        int n = 0;
        while ((n = recv(s, tmp, sizeof(tmp), 0)) > 0) {
            resp.append(tmp, static_cast<size_t>(n));
            if (resp.size() > (1u << 20)) break;
        }
        closesocket(s);
        return resp;
    }

    // CEF's /json/list is pretty-printed ("key": "value" — colon AND space),
    // so the scan must tolerate whitespace around the colon.
    std::vector<std::string> ExtractWsUrls(const std::string& body) {
        std::vector<std::string> urls;
        const std::string key = "\"webSocketDebuggerUrl\"";
        size_t pos = 0;
        while ((pos = body.find(key, pos)) != std::string::npos) {
            pos += key.size();
            auto skipWs = [&] {
                while (pos < body.size() && (body[pos] == ' ' || body[pos] == '\t' ||
                                             body[pos] == '\r' || body[pos] == '\n')) {
                    ++pos;
                }
            };
            skipWs();
            if (pos >= body.size() || body[pos] != ':') continue;
            ++pos;
            skipWs();
            if (pos >= body.size() || body[pos] != '"') continue;
            ++pos;
            const size_t end = body.find('"', pos);
            if (end == std::string::npos) break;
            urls.push_back(body.substr(pos, end - pos));
            pos = end;
        }
        return urls;
    }

    std::string JsonEscape(const std::string& in) {
        std::string out;
        out.reserve(in.size() + 64);
        for (unsigned char c : in) {
            switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
            }
        }
        return out;
    }

    // One masked text frame (client → server must be masked).
    void SendTextFrame(SOCKET s, const std::string& payload) {
        std::string frame;
        frame.push_back(static_cast<char>(0x81));  // FIN + opcode 1 (text)
        const size_t n = payload.size();
        if (n < 126) {
            frame.push_back(static_cast<char>(0x80 | n));
        } else if (n <= 0xFFFF) {
            frame.push_back(static_cast<char>(0x80 | 126));
            frame.push_back(static_cast<char>((n >> 8) & 0xFF));
            frame.push_back(static_cast<char>(n & 0xFF));
        } else {
            frame.push_back(static_cast<char>(0x80 | 127));
            for (int i = 7; i >= 0; --i) {
                frame.push_back(static_cast<char>((static_cast<uint64_t>(n) >> (8 * i)) & 0xFF));
            }
        }
        const char mask[4] = {0x1A, 0x2B, 0x3C, 0x4D};
        frame.append(mask, 4);
        std::string masked = payload;
        for (size_t i = 0; i < masked.size(); ++i) {
            masked[i] = static_cast<char>(masked[i] ^ mask[i & 3]);
        }
        frame += masked;
        send(s, frame.data(), static_cast<int>(frame.size()), 0);
    }

    bool WsSend(const std::string& wsUrl, const std::vector<std::string>& messages) {
        const std::string prefix = "ws://";
        if (wsUrl.rfind(prefix, 0) != 0) return false;

        std::string rest = wsUrl.substr(prefix.size());
        const size_t slash = rest.find('/');
        std::string hostPort = (slash == std::string::npos) ? rest : rest.substr(0, slash);
        const std::string path = (slash == std::string::npos) ? "/" : rest.substr(slash);

        int port = 80;
        const size_t colon = hostPort.find(':');
        if (colon != std::string::npos) {
            port = std::atoi(hostPort.c_str() + colon + 1);
            hostPort = hostPort.substr(0, colon);
        }

        SOCKET s = INVALID_SOCKET;
        if (!ConnectLoopback(s, port, 1500)) return false;

        const std::string req =
            "GET " + path + " HTTP/1.1\r\n"
            "Host: " + hostPort + ":" + std::to_string(port) + "\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n";
        send(s, req.data(), static_cast<int>(req.size()), 0);

        const std::string resp = RecvUntil(s, "\r\n\r\n", 8192);
        if (resp.find("101") == std::string::npos) {
            closesocket(s);
            return false;
        }

        for (const auto& m : messages) SendTextFrame(s, m);

        // Fire-and-forget: drain a little so the browser can process the
        // frames before the socket goes away, then close.
        char tmp[512];
        recv(s, tmp, sizeof(tmp), 0);
        closesocket(s);
        return true;
    }

}  // namespace

namespace CefInject {

    bool PushScript(const std::string& script, int port, bool registerForNewDocs) {
        if (port <= 0 || port > 65535 || script.empty() || !WsaReady()) return false;

        const std::string body = HttpGetTargets(port);
        if (body.empty()) {
            LOG_STEAMUICH_DEBUG("CefInject: no DevTools endpoint on 127.0.0.1:{}", port);
            return false;
        }

        const std::vector<std::string> urls = ExtractWsUrls(body);
        if (urls.empty()) {
            LOG_STEAMUICH_DEBUG("CefInject: endpoint up but no page targets yet");
            return false;
        }

        const std::string esc = JsonEscape(script);
        std::vector<std::string> messages = {
            // The document that is already open.
            "{\"id\":2,\"method\":\"Runtime.evaluate\",\"params\":{\"expression\":\"" + esc +
                "\",\"returnByValue\":false}}",
        };
        if (registerForNewDocs) {
            // Future documents (UI reloads, new windows). Registered only on
            // the first successful push: CDP never dedupes registrations, so
            // repeating it every cycle would stack one 9 KB copy per push in
            // every renderer.
            messages.insert(messages.begin(),
                "{\"id\":1,\"method\":\"Page.addScriptToEvaluateOnNewDocument\",\"params\":{\"source\":\"" +
                    esc + "\"}}");
        }

        int ok = 0;
        for (const auto& url : urls) {
            if (WsSend(url, messages)) ++ok;
        }
        LOG_STEAMUICH_INFO("CefInject: script pushed to {}/{} targets (reg={})",
                           ok, urls.size(), registerForNewDocs);
        return ok > 0;
    }

    void PushScriptAsync(std::string script, int port) {
        if (port <= 0) return;
        // One pusher per process: the loop never ends, so a second call (e.g.
        // a hot-reload republishing the assets) would stack another thread.
        static std::once_flag once;
        std::call_once(once, [script = std::move(script), port] {
            std::thread([script, port] {
                // The UI comes up several seconds after the bootstrap thread, and
                // the target list grows as windows are created. Once a push has
                // landed the new-document hook keeps covering reloads, so the loop
                // drops to cheap Runtime.evaluate re-pushes that also heal UI
                // documents recreated later (window reopen, crash recovery).
                bool registered = false;
                const int warmup[] = {2000, 3000, 5000, 8000, 13000, 21000, 30000};
                for (int d : warmup) {
                    Sleep(static_cast<DWORD>(d));
                    if (PushScript(script, port, !registered)) registered = true;
                }
                for (;;) {
                    Sleep(30000);
                    PushScript(script, port, !registered);
                }
            }).detach();
        });
    }

}  // namespace CefInject
