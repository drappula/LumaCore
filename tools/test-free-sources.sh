#!/usr/bin/env bash
# One-shot Free Sources self-test.
#
#   bash tools/test-free-sources.sh              # everything
#   bash tools/test-free-sources.sh --no-build   # skip MSBuild, use existing exes
#   bash tools/test-free-sources.sh 460951 7302141199497370222   # other depot/gid
#
# 1. builds ManifestContracts (unless --no-build)
# 2. runs the LumaCore provider contracts (chain order, UA gate, stale rejection)
# 3. runs the live route probe against the real mirrors + Valve CDN
# 4. runs the NeoMidra manifest contracts when that repo is next to this one
set -u
cd "$(dirname "$0")/.." || exit 1
MSB="/c/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/MSBuild/Current/Bin/MSBuild.exe"
NOBUILD=0
[ "${1:-}" = "--no-build" ] && { NOBUILD=1; shift; }
DEP="${1:-460951}"
GID="${2:-7302141199497370222}"
FAILED=0

note() { printf '\n=== %s\n' "$*"; }
ok()   { printf 'PASS  %s\n' "$*"; }
bad()  { printf 'FAIL  %s\n' "$*"; FAILED=1; }

note "1/4 build ManifestContracts"
if [ "$NOBUILD" = "1" ]; then
    ok "skipped (--no-build)"
elif [ -x "$MSB" ] && [ -f build/ManifestContracts.vcxproj ]; then
    if "$MSB" build/ManifestContracts.vcxproj -p:Configuration=Debug -p:Platform=x64 -v:m -m >/tmp/lc-contracts-build.log 2>&1; then
        ok "ManifestContracts built"
    else
        bad "ManifestContracts build, see /tmp/lc-contracts-build.log"
        grep -E "error C|error MSB" /tmp/lc-contracts-build.log | head -3
    fi
else
    bad "MSBuild or build/ManifestContracts.vcxproj missing"
fi

note "2/4 LumaCore provider contracts"
if [ -x ./build/Debug/ManifestContracts.exe ]; then
    if ./build/Debug/ManifestContracts.exe; then ok "contracts"; else bad "contracts"; fi
else
    bad "build/Debug/ManifestContracts.exe missing"
fi

note "3/4 live Free Sources probe (depot=$DEP gid=$GID)"
if bash tools/probe-free-sources.sh "$DEP" "$GID"; then
    ok "live probe"
else
    bad "probe"
fi

note "4/4 NeoMidra manifest contracts"
NM="../NeoMidra"
if [ -x "$NM/.venv/Scripts/python.exe" ]; then
    if (cd "$NM" && ./.venv/Scripts/python.exe -m unittest discover -s tests -p test_manifest_contracts.py); then
        ok "NeoMidra contracts"
    else
        bad "NeoMidra contracts"
    fi
else
    ok "skipped (no $NM/.venv)"
fi

note "result"
if [ "$FAILED" = "0" ]; then
    printf 'All checks passed.\n'
else
    printf 'Something failed above; scroll up for the first failure.\n'
fi
exit "$FAILED"
