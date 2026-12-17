// LumaCore — Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#pragma once

#include <windows.h>
#include <cstdint>

// RTTI vtable resolver.
//
// The pattern TOML hands back a function RVA. That breaks differently from a
// wrong signature: when a class gains a virtual, the slot you believe is
// GetSteamID still holds a valid, verifiable, *wrong* function, so no signature
// check can catch it. A vtable index carries no bytes to verify.
//
// MSVC leaves a Complete Object Locator behind every static vtable, and the
// locator points at the TypeDescriptor holding the mangled class name. That is
// a link the binary carries about itself, independent of method order, so it
// survives recompiles that shuffle slots.
//
// Scope: this resolves a class to its vtable base and slot count. It does not
// name individual slots — that needs a disassembly xref pass, which this unit
// deliberately omits. Use it to locate a vtable (or to verify that an index is
// still inside the table) and to feed IpcSpecLoader with the live slot count.
//
// Cost: one linear pass over the non-executable sections on first use, then a
// cached name map. steamclient64.dll yields ~6.3k vtables / 110 interface maps.
namespace LumaCore::rtti {

    struct VTable {
        void*    address = nullptr; // vtable base (slot 0)
        uint32_t slots   = 0;       // consecutive slots pointing into .text
    };

    // Resolves className to its vtable. Accepts either a bare class name
    // ("IClientUser") or a full decorated RTTI name ("?$InterfaceMapBase@VIClientUser@@@@"
    // or ".?AVIClientUser@@"). For a bare name the ".?AV" prefix is added and the
    // terminator '@' is required, so "IClientUser" does not match "IClientUserStats".
    //
    // Returns a VTable with address == nullptr when the class is absent from the
    // module. Never throws, never blocks on IO. Safe to call from any thread.
    VTable FindVTable(HMODULE module, const char* className);

    // Resolves Steam's generated interface map for an interface name
    // ("IClientUser"). That map is the concrete class Steam actually calls
    // through, so it is the table an index hook must target; its slots track
    // the interface declaration, which is why its count is the cheap drift
    // check. Missing interface maps are normal on newer/older builds.
    VTable FindInterfaceMap(HMODULE module, const char* interfaceName);

    // Convenience: vtable base + index * sizeof(void*), nullptr when the class is
    // absent or the index is past the end of the slot run.
    void* ResolveSlot(HMODULE module, const char* className, uint32_t index);

    // Drops the per-module cache. Called from LumaCore::Detach so a reloaded
    // module does not resolve against stale addresses.
    void Reset();

} // namespace LumaCore::rtti
