// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "ProviderCredentials.h"
#include "DepotCachePublisher.h"
#include <algorithm>
#include <array>
#include <windows.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <toml++/toml.hpp>

ProviderCredentials::Snapshot::~Snapshot() {
    for (auto* s : {&hubcap, &ryuuPremium, &ryuuReseller, &depotbox})
        if (!s->empty()) SecureZeroMemory(s->data(), s->size());
}
std::string ProviderCredentials::AccountId(std::string_view provider, std::string_view secret) {
    std::string input(provider);
    input.push_back('\0'); input.append(secret);
    std::array<unsigned char, 32> digest{};
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    auto result = BCryptHash(alg, nullptr, 0, reinterpret_cast<PUCHAR>(input.data()), static_cast<ULONG>(input.size()), digest.data(), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(alg, 0);
    SecureZeroMemory(input.data(), input.size());
    if (result < 0) return {};
    constexpr char hex[] = "0123456789abcdef";
    std::string out;
    for (auto b : digest) { out.push_back(hex[b >> 4]); out.push_back(hex[b & 15]); }
    return out;
}
std::shared_ptr<const ProviderCredentials::Snapshot> ProviderCredentials::Load(const std::filesystem::path& path) {
    auto out = std::make_shared<Snapshot>();
    std::string encrypted;
    if (!DepotCachePublisher::Read(path, 65536, encrypted)) {
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) out->status = Status::Malformed;
        return out;
    }
    out->revision = AccountId("credential-blob", encrypted);
    DATA_BLOB in{static_cast<DWORD>(encrypted.size()), reinterpret_cast<BYTE*>(encrypted.data())}, plain{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain)) {
        out->status = Status::Undecryptable; return out;
    }
    struct Clear { DATA_BLOB& data; ~Clear() { SecureZeroMemory(data.pbData, data.cbData); LocalFree(data.pbData); } } clear{plain};
    out->status = Status::Malformed;
    if (plain.cbData > 32768) return out;
    try {
        auto table = toml::parse(std::string_view(reinterpret_cast<char*>(plain.pbData), plain.cbData));
        if (table["schema_version"].value_or(int64_t(0)) != 1) return out;
        const std::pair<const char*, std::string*> fields[] = {
            {"hubcap_api_key", &out->hubcap}, {"ryuu_premium_key", &out->ryuuPremium},
            {"ryuu_reseller_key", &out->ryuuReseller}, {"depotbox_api_key", &out->depotbox}
        };
        for (const auto& [name, dest] : fields) {
            if (!table.contains(name)) continue;
            auto* value = table[name].as_string();
            if (!value || value->get().size() > 4096 || !std::all_of(value->get().begin(), value->get().end(),
                [](unsigned char c) { return c >= 32 && c < 127; })) return out;
            *dest = value->get();
            SecureZeroMemory(value->get().data(), value->get().size());
        }
        out->status = Status::Ready;
    } catch (...) { out->status = Status::Malformed; }
    return out;
}
