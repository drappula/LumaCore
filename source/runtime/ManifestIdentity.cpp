// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
#include "ManifestIdentity.h"
#include "steam_messages.pb.h"
#include <array>
#include <limits>

namespace {
    bool U32(std::string_view b, size_t& p, uint32_t& v) {
        if (p > b.size() || b.size() - p < 4) return false;
        v = 0;
        for (unsigned i = 0; i < 4; ++i)
            v |= uint32_t(static_cast<unsigned char>(b[p++])) << (8 * i);
        return true;
    }
    bool Varint(std::string_view b, size_t& p, uint64_t& v) {
        v = 0;
        for (unsigned i = 0; i < 10 && p < b.size(); ++i) {
            const auto c = static_cast<unsigned char>(b[p++]);
            if (i == 9 && c > 1) return false;
            v |= uint64_t(c & 127) << (7 * i);
            if (!(c & 128)) return i == 0 || c != 0;
        }
        return false;
    }
    enum class Kind { Payload, File, Chunk, Metadata, Signature };
    // Bound wire parsing before protobuf allocation; reject noncanonical IDs
    // and recurse only into the three known payload message shapes.
    bool Wire(std::string_view b, Kind kind, size_t& fields) {
        size_t p = 0;
        unsigned ids = 0;
        while (p < b.size()) {
            if (++fields > 4000000) return false;
            uint64_t tag = 0, value = 0;
            if (!Varint(b, p, tag) || tag >> 3 == 0 || tag >> 3 > 0x1fffffff) return false;
            const unsigned field = static_cast<unsigned>(tag >> 3);
            const unsigned wire = static_cast<unsigned>(tag & 7);
            if (kind == Kind::Metadata && field <= 9 && wire != 0) return false;
            if (kind == Kind::File && field <= 7) {
                const unsigned expected = field == 2 || field == 3 ? 0 : 2;
                if (wire != expected) return false;
            }
            if (kind == Kind::Chunk && field <= 5) {
                const unsigned expected = field == 1 ? 2 : field == 2 ? 5 : 0;
                if (wire != expected) return false;
            }
            if (kind == Kind::Metadata && field <= 2) {
                if (ids & (1u << field)) return false;
                ids |= 1u << field;
            }
            switch (wire) {
            case 0:
                if (!Varint(b, p, value)) return false;
                if (kind == Kind::Metadata && (field == 1 || field == 3 || (field >= 7 && field <= 9))
                    && value > UINT32_MAX) return false;
                if (kind == Kind::Metadata && field == 4 && value > 1) return false;
                if (((kind == Kind::File && field == 3) || (kind == Kind::Chunk && (field == 4 || field == 5)))
                    && value > UINT32_MAX) return false;
                break;
            case 1:
                if (b.size() - p < 8) return false;
                p += 8;
                break;
            case 2: {
                if (!Varint(b, p, value) || value > b.size() - p) return false;
                auto child = b.substr(p, static_cast<size_t>(value));
                if (kind == Kind::Payload && field == 1 && !Wire(child, Kind::File, fields)) return false;
                if (kind == Kind::File && field == 6 && !Wire(child, Kind::Chunk, fields)) return false;
                p += static_cast<size_t>(value);
                break;
            }
            case 5:
                if (b.size() - p < 4) return false;
                p += 4;
                break;
            default: return false;
            }
            if (kind == Kind::Payload && field == 1 && wire != 2) return false;
            if (kind == Kind::File && field == 6 && wire != 2) return false;
            if (kind == Kind::Signature && field == 1 && wire != 2) return false;
        }
        return kind != Kind::Metadata || ids == 6;
    }
}

bool ManifestIdentity::Inspect(std::string_view bytes, Identity& out, size_t limit) {
    out = {};
    if (bytes.size() > limit || bytes.size() < 28) return false;
    size_t cursor = 0, fields = 0;
    std::string_view metadata;
    constexpr std::array<uint32_t, 3> magic{0x71F617D0, 0x1F4812BE, 0x1B81B817};
    constexpr std::array<Kind, 3> kinds{Kind::Payload, Kind::Metadata, Kind::Signature};
    for (size_t i = 0; i < magic.size(); ++i) {
        uint32_t marker = 0, length = 0;
        if (!U32(bytes, cursor, marker) || marker != magic[i] || !U32(bytes, cursor, length)
            || length > bytes.size() - cursor || (i && length > 65536)) return false;
        auto section = bytes.substr(cursor, length);
        if (!Wire(section, kinds[i], fields)) return false;
        if (i == 1) metadata = section;
        cursor += length;
    }
    uint32_t terminal = 0;
    if (!U32(bytes, cursor, terminal) || terminal != 0x32C415AB || cursor != bytes.size()) return false;
    LumaContentManifestMetadata parsed;
    if (!parsed.ParseFromArray(metadata.data(), static_cast<int>(metadata.size()))
        || !parsed.has_depot_id() || !parsed.has_gid_manifest()
        || !parsed.depot_id() || !parsed.gid_manifest()) return false;
    out = {parsed.depot_id(), parsed.gid_manifest()};
    return true;
}

bool ManifestIdentity::Matches(std::string_view bytes, uint32_t depotId, uint64_t gid, size_t limit) {
    Identity id;
    return Inspect(bytes, id, limit) && id.depotId == depotId && id.gid == gid;
}
