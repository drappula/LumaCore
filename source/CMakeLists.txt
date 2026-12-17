cmake_minimum_required(VERSION 3.20)
project(LumaCore VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

set(CMAKE_CONFIGURATION_TYPES "Debug;Release" CACHE STRING "" FORCE)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(LcLua)
include(LcDetours)
include(LcSpdlog)
include(LcProtobuf)
include(LcTomlplusplus)
include(LcLogMacros)
include(LcManifestDeps)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/runtime/ManifestRetry.js" MANIFEST_RETRY_SCRIPT)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "runtime/ManifestRetry.js")
configure_file("cmake/ManifestRetryScript.h.in" "generated/ManifestRetryScript.h" @ONLY)

# ---------------------------------------------------------------------------
# Version resolution: written into generated/LumaCoreVersion.h and surfaced in
# status.json as "lumacore_version". CI passes -DLUMACORE_VERSION=<release tag>
# because the tag is created only after the build; local builds derive it from
# git describe; a non-git source tree falls back to "dev".
if(NOT DEFINED LUMACORE_VERSION OR LUMACORE_VERSION STREQUAL "")
    find_package(Git QUIET)
    if(GIT_EXECUTABLE)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" describe --tags --dirty --always
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            OUTPUT_VARIABLE _lc_git_version
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )
    endif()
    if(_lc_git_version)
        set(LUMACORE_VERSION "${_lc_git_version}")
    else()
        set(LUMACORE_VERSION "dev")
    endif()
endif()
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/LumaCoreVersion.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/LumaCoreVersion.h"
    @ONLY
)

# protobuf may already have supplied its runtime targets without exposing the
# executable target under the unqualified name "protoc". Resolve the compiler
# independently so code generation works with either the locally built target
# or a package-provided protobuf::protoc / protoc executable.
if(TARGET protoc)
    set(LUMACORE_PROTOC_COMMAND "$<TARGET_FILE:protoc>")
    set(LUMACORE_PROTOC_DEPENDENCY protoc)
elseif(TARGET protobuf::protoc)
    set(LUMACORE_PROTOC_COMMAND "$<TARGET_FILE:protobuf::protoc>")
    set(LUMACORE_PROTOC_DEPENDENCY protobuf::protoc)
else()
    if(DEFINED Protobuf_PROTOC_EXECUTABLE AND EXISTS "${Protobuf_PROTOC_EXECUTABLE}")
        set(_LUMACORE_PROTOC_EXE "${Protobuf_PROTOC_EXECUTABLE}")
    elseif(DEFINED protobuf_PROTOC_EXE AND EXISTS "${protobuf_PROTOC_EXE}")
        set(_LUMACORE_PROTOC_EXE "${protobuf_PROTOC_EXE}")
    else()
        find_program(_LUMACORE_PROTOC_EXE NAMES protoc protoc.exe)
    endif()

    if(NOT _LUMACORE_PROTOC_EXE)
        message(FATAL_ERROR
            "Protobuf runtime targets were found, but no protoc compiler is available. "
            "Install a protoc executable compatible with the protobuf runtime or "
            "remove the external protobuf targets so LcProtobuf can build its pinned protoc.")
    endif()

    set(LUMACORE_PROTOC_COMMAND "${_LUMACORE_PROTOC_EXE}")
    set(LUMACORE_PROTOC_DEPENDENCY "${_LUMACORE_PROTOC_EXE}")
    message(STATUS "LumaCore protobuf compiler: ${_LUMACORE_PROTOC_EXE}")
endif()

set(PROTO_SRC "${CMAKE_CURRENT_SOURCE_DIR}/proto/steam_messages.proto")
set(PROTO_GEN_DIR       "${CMAKE_CURRENT_BINARY_DIR}/proto")
set(PROTO_GEN_LITE_DIR  "${CMAKE_CURRENT_BINARY_DIR}/proto_lite")

add_custom_command(
    OUTPUT "${PROTO_GEN_DIR}/steam_messages.pb.cc"
           "${PROTO_GEN_DIR}/steam_messages.pb.h"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${PROTO_GEN_DIR}"
    COMMAND "${LUMACORE_PROTOC_COMMAND}"
        "--cpp_out=${PROTO_GEN_DIR}"
        "-I${CMAKE_CURRENT_SOURCE_DIR}/proto"
        "${PROTO_SRC}"
    DEPENDS "${PROTO_SRC}" ${LUMACORE_PROTOC_DEPENDENCY}
    COMMENT "Generating protobuf full-Message sources (Debug)"
)

add_custom_command(
    OUTPUT "${PROTO_GEN_LITE_DIR}/steam_messages.pb.cc"
           "${PROTO_GEN_LITE_DIR}/steam_messages.pb.h"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${PROTO_GEN_LITE_DIR}"
    COMMAND "${LUMACORE_PROTOC_COMMAND}"
        "--cpp_out=lite:${PROTO_GEN_LITE_DIR}"
        "-I${CMAKE_CURRENT_SOURCE_DIR}/proto"
        "${PROTO_SRC}"
    DEPENDS "${PROTO_SRC}" ${LUMACORE_PROTOC_DEPENDENCY}
    COMMENT "Generating protobuf lite-MessageLite sources (Release)"
)

add_library(LumaCore SHARED
    core/entry.cpp
    core/Orchestrator.cpp

    runtime/Ticket.cpp
    runtime/Logger.cpp
    runtime/HookStatus.cpp
    runtime/DirWatch.cpp
    runtime/Diagnostics.cpp
    runtime/VehUtil.cpp
    runtime/RuntimeHttp.cpp
    runtime/ManifestFetch.cpp
    runtime/ManifestIdentity.cpp
    runtime/ManifestContext.cpp
    runtime/ManifestRetry.cpp
    runtime/DepotCachePublisher.cpp
    runtime/ManifestProviders.cpp
    runtime/ProviderCredentials.cpp
    runtime/ProviderQuota.cpp
    runtime/ProtectionProbe.cpp
    runtime/RemoteTools.cpp
    runtime/IpcSpecLoader.cpp
    runtime/BootDiag.cpp
    runtime/CredentialStore.cpp
    runtime/EticketFetcher.cpp
    runtime/TicketProvider.cpp
    runtime/ProcessInspect.cpp
    runtime/IntegrityScanner.cpp
    runtime/LibraryInjector.cpp

    patterns/ByteScan.cpp
    patterns/PatternSig.cpp
    patterns/PatternFetcher.cpp
    patterns/RttiVtables.cpp

    config/LuaState.cpp
    config/LuaBindings.cpp
    config/LuaQuery.cpp
    config/Settings.cpp

    hooks/client/DepotKeys.cpp
    hooks/client/IPCBus.cpp
    hooks/client/CmdUser.cpp
    hooks/client/CmdUtils.cpp
    hooks/client/ManifestBind.cpp
    hooks/client/DepotManifestLoad.cpp
    hooks/client/PacketRouter.cpp
    hooks/client/NetPacket.cpp
    hooks/client/NetPacket_AccessToken.cpp
    hooks/client/NetPacket_UserStats.cpp
    hooks/client/NetPacket_AchievementUi.cpp
    hooks/client/AchievementLedger.cpp
    hooks/client/NetPacket_ETicket.cpp
    hooks/client/NetPacket_Manifest.cpp
    hooks/client/NetPacket_OnlineFix.cpp
    hooks/client/NetPacket_SteamStub.cpp
    hooks/client/PackagePatch.cpp
    hooks/client/RichPresence.cpp
    hooks/client/LicenseHooks.cpp
    hooks/client/StringFind.cpp
    hooks/client/PipeWatch.cpp
    hooks/client/AuthWindow.cpp
    hooks/client/AsyncTicketMap.cpp
    hooks/client/DecryptionKeyHook.cpp
    hooks/client/PendingCallMap.cpp
    hooks/client/OnlineFixInject.cpp
    hooks/client/ProcessExtension.cpp
    hooks/client/SteamStubAuto.cpp
    hooks/client/SteamStubTicket.cpp
    hooks/client/IpcMethodLoader.cpp
    hooks/client/IpcDispatch.cpp
    hooks/client/IpcHooks.cpp
    hooks/client/IpcHandlers_ISteamUser.cpp
    hooks/client/IpcHandlers_ISteamUtils.cpp
    hooks/client/DenuvoAuthenticator.cpp

    hooks/capture/RuntimeCapture.cpp

    hooks/ui/SteamUI.cpp
    hooks/ui/RemoveGame.cpp
    hooks/ui/CefInject.cpp
    hooks/ui/StatusWriter.cpp

    $<$<CONFIG:Debug>:${PROTO_GEN_DIR}/steam_messages.pb.cc>
    $<$<CONFIG:Release>:${PROTO_GEN_LITE_DIR}/steam_messages.pb.cc>
)

target_include_directories(LumaCore PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/generated
    $<$<CONFIG:Debug>:${PROTO_GEN_DIR}>
    $<$<CONFIG:Release>:${PROTO_GEN_LITE_DIR}>
)

target_link_libraries(LumaCore PRIVATE
    lua_static
    detours
    $<$<CONFIG:Debug>:libprotobuf>
    $<$<CONFIG:Release>:libprotobuf-lite>
    tomlplusplus::tomlplusplus
    $<$<CONFIG:Debug>:spdlog::spdlog>
    winhttp
    bcrypt
    ws2_32
    crypt32
    lc_manifest_zip
    lc_manifest_json
)

target_compile_definitions(LumaCore PRIVATE
    $<$<CONFIG:Debug>:LUMACORE_LOGGING_ENABLED>
    LUMACORE_DIAGNOSTICS_ENABLED
)

# ---------------------------------------------------------------------------
# LumaCorePayload — DLL injected into a game launched with -onlinefix
# ---------------------------------------------------------------------------
add_library(LumaCorePayload SHARED
    payload/LumaCorePayload/LumaCorePayloadEntry.cpp
    payload/LumaCorePayload/LcPayloadLogging.cpp
    payload/LumaCorePayload/WebHelperHtmlRedirect.cpp
    payload/LumaCorePayload/EpicOnlineBridge.cpp
    payload/LumaCorePayload/PayloadPropagator.cpp
)
set_target_properties(LumaCorePayload PROPERTIES PREFIX "" OUTPUT_NAME "LumaCorePayload")
target_include_directories(LumaCorePayload PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/payload/LumaCorePayload
)
target_link_libraries(LumaCorePayload PRIVATE detours psapi)
target_compile_definitions(LumaCorePayload PRIVATE
    $<$<CONFIG:Debug>:LUMACORE_PAYLOAD_LOGGING_ENABLED>
    # Same string LumaCore is built with; the host compares it before injecting,
    # so a payload left over from another release is refused instead of loaded
    # as code into a game.
    LUMACORE_VERSION="${LUMACORE_VERSION}"
)

# ---------------------------------------------------------------------------
# xinput1_4.dll hijack — the loader DLL placed alongside Steam.
# ---------------------------------------------------------------------------
add_library(xinput1_4 SHARED
    proxy/LcXInputProxy.cpp
    proxy/LcXInputProxy.def
)
set_target_properties(xinput1_4 PROPERTIES PREFIX "" OUTPUT_NAME "xinput1_4")

# ---------------------------------------------------------------------------
# version.dll proxy — EARLY LumaCore loader placed alongside Steam.
#
# version.dll is a static import of steam.exe (module index ~18), so this loads
# during loader init, before Steam's main() and ~1s before steamwebhelper is
# spawned. That is what lets the process-creation hooks exist in time to append
# CEF's --remote-debugging-port ([dev] cef_debug_port). The xinput1_4 proxy is
# pulled in far too late for that (module index ~126).
# ---------------------------------------------------------------------------
add_library(LcVersionProxy SHARED
    proxy/LcVersionProxy.cpp
    proxy/LcVersionProxy.def
)
set_target_properties(LcVersionProxy PROPERTIES PREFIX "" OUTPUT_NAME "version")

option(LUMACORE_MANIFEST_TESTS "Build isolated manifest contract tests" OFF)
if(LUMACORE_MANIFEST_TESTS)
    enable_testing()
    add_executable(ManifestContracts
        tests/ManifestContracts.cpp tests/ManifestStubs.cpp
        runtime/ManifestFetch.cpp runtime/ManifestIdentity.cpp runtime/ManifestContext.cpp
        runtime/ManifestProviders.cpp runtime/ProviderCredentials.cpp runtime/ProviderQuota.cpp
        runtime/DepotCachePublisher.cpp runtime/RuntimeHttp.cpp
        "${PROTO_GEN_LITE_DIR}/steam_messages.pb.cc")
    target_include_directories(ManifestContracts PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
        "${CMAKE_CURRENT_BINARY_DIR}/generated" "${PROTO_GEN_LITE_DIR}")
    target_link_libraries(ManifestContracts PRIVATE libprotobuf-lite tomlplusplus::tomlplusplus
        lc_manifest_zip lc_manifest_json winhttp bcrypt crypt32)
    add_test(NAME ManifestContracts COMMAND ManifestContracts "${CMAKE_CURRENT_BINARY_DIR}/manifest-test-data")
    add_executable(ManifestSettings tests/ManifestSettings.cpp config/Settings.cpp)
    target_include_directories(ManifestSettings PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_link_libraries(ManifestSettings PRIVATE tomlplusplus::tomlplusplus)
    add_test(NAME ManifestSettings COMMAND ManifestSettings "${CMAKE_CURRENT_BINARY_DIR}/manifest-test-data")
    add_executable(ManifestLuaPolicy tests/ManifestLuaPolicy.cpp tests/ManifestLuaStubs.cpp
        config/LuaState.cpp config/LuaBindings.cpp config/LuaQuery.cpp runtime/RuntimeHttp.cpp)
    target_include_directories(ManifestLuaPolicy PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} "${CMAKE_CURRENT_BINARY_DIR}/generated" "${PROTO_GEN_LITE_DIR}")
    target_link_libraries(ManifestLuaPolicy PRIVATE lua_static winhttp tomlplusplus::tomlplusplus)
    add_test(NAME ManifestLuaPolicy COMMAND ManifestLuaPolicy "${CMAKE_CURRENT_BINARY_DIR}/manifest-test-data")
    add_executable(ManifestRecovery tests/ManifestRecovery.cpp runtime/ManifestRetry.cpp
        runtime/DepotCachePublisher.cpp runtime/ManifestIdentity.cpp "${PROTO_GEN_LITE_DIR}/steam_messages.pb.cc")
    target_include_directories(ManifestRecovery PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
        "${CMAKE_CURRENT_BINARY_DIR}/generated" "${PROTO_GEN_LITE_DIR}")
    target_link_libraries(ManifestRecovery PRIVATE libprotobuf-lite lc_manifest_json)
    add_test(NAME ManifestRecovery COMMAND ManifestRecovery "${CMAKE_CURRENT_BINARY_DIR}/manifest-test-data")
endif()

# SteamUI policy tests. The app-overview decision is a header-only, dependency
# free unit, so this target builds with no protobuf, no Detours and no Steam
# module: it compiles the exact code the fill hook runs and nothing else.
option(LUMACORE_STEAMUI_TESTS "Build isolated SteamUI policy tests" OFF)
if(LUMACORE_STEAMUI_TESTS)
    enable_testing()
    add_executable(AppOverviewPolicy tests/AppOverviewPolicy.cpp)
    target_include_directories(AppOverviewPolicy PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME AppOverviewPolicy COMMAND AppOverviewPolicy)
endif()

# Dependency-free unit tests. Every target here compiles a pure header with no
# protobuf, no Detours and no Steam module, so the suite runs on a machine that
# has never launched Steam.
option(LUMACORE_UNIT_TESTS "Build the dependency-free policy unit tests" OFF)
if(LUMACORE_UNIT_TESTS)
    enable_testing()
    foreach(_unit SignatureScan AcfPolicy)
        add_executable(${_unit} tests/${_unit}.cpp)
        target_include_directories(${_unit} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        add_test(NAME ${_unit} COMMAND ${_unit})
    endforeach()
endif()




