// LumaCore — Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#include "patterns/RttiVtables.h"

#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace LumaCore::rtti {

namespace {

    // The COL's signature field is 0 in the MSVC docs for x64 but this Steam
    // build emits 1, so it is not a reliable filter. What is reliable: the
    // locator must carry a non-null ClassHierarchyDescriptor and a
    // TypeDescriptor whose name starts with ".?A". Validating through the
    // vtable back-pointer instead of scanning for locators is also what keeps
    // phantom matches out — scanning for locators found zero real vtables.
    struct Section {
        std::uint8_t* begin = nullptr;
        std::size_t   size  = 0;
        DWORD         rva   = 0;
        bool          exec  = false;
        bool          ok    = false;
    };

    struct Image {
        bool              valid = false;
        std::uint8_t*     base  = nullptr;
        std::vector<Section> sections;
        std::uintptr_t    execLo = 0;
        std::uintptr_t    execHi = 0;
        std::unordered_map<std::string, VTable> vtables;
    };

    std::mutex g_lock;
    std::unordered_map<HMODULE, Image> g_images;

    bool BuildImage(HMODULE mod, Image& img)
    {
        auto* base = reinterpret_cast<std::uint8_t*>(mod);
        auto* dos = reinterpret_cast<PIMAGE_DOS_HEADER>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;

        auto* nt = reinterpret_cast<PIMAGE_NT_HEADERS>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

        img.base = base;
        auto* sec = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
            Section s;
            s.rva  = sec->VirtualAddress;
            s.size = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
            s.exec = (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
            s.begin = base + s.rva;
            s.ok = s.size != 0;
            img.sections.push_back(s);

            if (s.exec && !img.execLo) {
                img.execLo = reinterpret_cast<std::uintptr_t>(s.begin);
                img.execHi = img.execLo + s.size;
            }
        }
        img.valid = img.execLo != 0;
        return img.valid;
    }

    // RVA -> host pointer, only when the whole read fits inside one section.
    const std::uint8_t* At(const Image& img, std::uint32_t rva, std::size_t need)
    {
        for (const auto& s : img.sections) {
            if (!s.ok || rva < s.rva) continue;
            if (rva - s.rva + need > s.size) continue;
            return s.begin + (rva - s.rva);
        }
        return nullptr;
    }

    const char* DescriptorName(const Image& img, std::uint32_t tdRva)
    {
        // TypeDescriptor: vftable(8), spare(8), inline mangled name.
        const auto* td = At(img, tdRva, 19);
        if (!td) return nullptr;
        const auto* name = reinterpret_cast<const char*>(td + 16);
        if (std::memcmp(name, ".?A", 3) != 0) return nullptr;

        // Bound the scan to the containing section so a missing terminator
        // cannot walk off into unrelated sections.
        for (const auto& s : img.sections) {
            if (tdRva < s.rva || tdRva - s.rva >= s.size) continue;
            const std::size_t consumed = tdRva - s.rva + 16;
            if (consumed >= s.size) return nullptr;
            const std::size_t room = s.size - consumed;
            const auto* p = reinterpret_cast<const std::uint8_t*>(name);
            for (std::size_t i = 0; i + 1 < room && i < 512; ++i) {
                if (p[i] == 0) return name;
            }
            return nullptr;
        }
        return nullptr;
    }

    // Counts the slot run starting at vtRva, stopping at the first entry that
    // does not point into code. 4096 is a safety rail, not a real limit
    // (the largest table observed is 475).
    std::uint32_t CountSlots(const Image& img, std::uint32_t vtRva)
    {
        std::uint32_t n = 0;
        for (;;) {
            const auto* p = At(img, vtRva + n * static_cast<std::uint32_t>(sizeof(void*)), sizeof(void*));
            if (!p) break;
            std::uintptr_t v = 0;
            std::memcpy(&v, p, sizeof(v));
            if (v < img.execLo || v >= img.execHi) break;
            if (++n >= 4096) break;
        }
        return n;
    }

    void BuildVtables(Image& img)
    {
        const std::uintptr_t lo = reinterpret_cast<std::uintptr_t>(img.base);

        for (const auto& s : img.sections) {
            if (!s.ok || s.exec) continue;

            // Walk 8-aligned: the run of slot pointers is what proves this is a
            // vtable, and the qword before it is the locator reference.
            for (std::size_t off = 0; off + 2 * sizeof(void*) <= s.size; off += sizeof(void*)) {
                auto* p = s.begin + off;
                std::uintptr_t first = 0;
                std::memcpy(&first, p, sizeof(first));
                if (first < img.execLo || first >= img.execHi) continue;

                std::uintptr_t col = 0;
                std::memcpy(&col, p - sizeof(void*), sizeof(col));
                if (col < lo || col >= lo + 0x40000000ULL) continue;

                const std::uint32_t colRva = static_cast<std::uint32_t>(col - lo);
                const auto* fields = At(img, colRva, 20);
                if (!fields) continue;

                std::uint32_t pTypeDesc = 0, pClassDesc = 0;
                std::memcpy(&pTypeDesc, fields + 12, 4);
                std::memcpy(&pClassDesc, fields + 16, 4);
                if (!pTypeDesc || !pClassDesc) continue;

                const char* name = DescriptorName(img, pTypeDesc);
                if (!name) continue;

                const std::uint32_t vtRva = static_cast<std::uint32_t>(
                    reinterpret_cast<std::uintptr_t>(p) - lo);
                const std::uint32_t slots = CountSlots(img, vtRva);
                if (!slots) continue;

                // First occurrence wins. Secondary base subobjects repeat the
                // same descriptor with a non-zero locator offset; the primary
                // table is the one the interface map uses.
                img.vtables.emplace(name, VTable{reinterpret_cast<void*>(p), slots});
            }
        }
    }

    Image& GetImage(HMODULE mod)
    {
        auto& img = g_images[mod];
        if (!img.valid) {
            if (!BuildImage(mod, img)) return img;
            BuildVtables(img);
        }
        return img;
    }

} // namespace

VTable FindVTable(HMODULE module, const char* className)
{
    if (!module || !className || !*className) return {};
    std::lock_guard<std::mutex> guard(g_lock);
    auto& img = GetImage(module);
    if (!img.valid) return {};

    if (std::strncmp(className, ".?A", 3) == 0) {
        const auto hit = img.vtables.find(className);
        return hit != img.vtables.end() ? hit->second : VTable{};
    }

    // Exact class only: the trailing "@@" is part of the key, so "IClientUser"
    // does not match "IClientUserStats" or an InterfaceMapBase instantiation.
    const auto hit = img.vtables.find(std::string(".?AV") + className + "@@");
    return hit != img.vtables.end() ? hit->second : VTable{};
}

VTable FindInterfaceMap(HMODULE module, const char* interfaceName)
{
    if (!interfaceName || !*interfaceName) return {};
    std::string key = ".?AV?$InterfaceMapBase@V";
    key += interfaceName;
    key += "@@@@";
    return FindVTable(module, key.c_str());
}

void* ResolveSlot(HMODULE module, const char* className, uint32_t index)
{
    const auto vt = FindVTable(module, className);
    if (!vt.address || index >= vt.slots) return nullptr;
    return static_cast<void**>(vt.address)[index];
}

void Reset()
{
    std::lock_guard<std::mutex> guard(g_lock);
    g_images.clear();
}

} // namespace LumaCore::rtti
