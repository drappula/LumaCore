#!/usr/bin/env bash
# Free Sources live probe — no Steam needed.
#
# Walks the same chain LumaCore walks (luatools -> manifestdex -> steamrun ->
# wudrm) for one depot/GID, then redeems the first working request code on the
# Steam content server and validates the manifest identity with the contract
# binary. Read-only: nothing is published, everything lands in .probe/.
#
#   tools/probe-free-sources.sh                       # Katana ZERO, known good
#   tools/probe-free-sources.sh <depotId> <gid>
#
# Needs: curl, node. ManifestContracts.exe (optional) for identity validation.
set -u
cd "$(dirname "$0")/.." || exit 1

DEP="${1:-460951}"
GID="${2:-7302141199497370222}"
UA_FREE="LumaCore-FreeSources/1.0"
UA_CDN="Valve/Steam HTTP Client 1.0"
TMP=".probe"
CONTRACTS="./build/Debug/ManifestContracts.exe"
mkdir -p "$TMP"

get() { # get <out> <url> <ua> -> prints http status
    curl -sS -m "${4:-12}" -A "$3" -o "$1" -w '%{http_code}' "$2" 2>/dev/null || printf '000'
}
size_of() { [ -f "$1" ] && wc -c < "$1" | tr -d ' ' || printf 0; }
preview() { head -c 60 "$1" 2>/dev/null | tr -d '\0\n\r' | cut -c1-60; }
json_code() { # json_code <file> -> prints "content"/"manifest_request_code"/"code"
    node -e 'const fs=require("fs");try{const j=JSON.parse(fs.readFileSync(process.argv[1],"utf8").trim());const v=j.content||j.manifest_request_code||j.code;if(v)process.stdout.write(String(v))}catch(e){}' "$1" 2>/dev/null
}
identity() { # identity <manifest> -> "ok" / "MISMATCH" / "skipped"
    [ -x "$CONTRACTS" ] || { printf 'skipped'; return; }
    if "$CONTRACTS" --manifest "$1" "$DEP" "$GID" >/dev/null 2>&1; then printf 'ok'; else printf 'MISMATCH'; fi
}

printf 'depot=%s gid=%s\n\n' "$DEP" "$GID"

# ── 1. luatools: raw manifest, first in the chain ────────────────────────────
http=$(get "$TMP/luatools.manifest" "https://manifest.luastools.xyz/m/$DEP/$GID" "$UA_FREE")
bytes=$(size_of "$TMP/luatools.manifest")
printf '[1] luatools     http=%s bytes=%s' "$http" "$bytes"
if [ "$http" = "200" ] && [ "$bytes" -gt 100 ]; then
    verdict=$(identity "$TMP/luatools.manifest")
    printf ' identity=%s' "$verdict"
    [ "$verdict" = "ok" ] && printf '  <- Free Sources would stop here (free/luatools)'
fi
printf '\n'

# ── 2..4. request-code mirrors, in chain order ───────────────────────────────
MRC=""
MRC_NAME=""
i=2
# Each mirror gates on its own User-Agent string (ManifestDeX 403s everything else).
for entry in "manifestdex|https://manifest.manifestdex.com/$GID|ManifestDeX/1.0" \
             "steamrun|https://manifest.steam.run/api/manifest/$GID|Valve/Steam HTTP Client 1.0" \
             "wudrm|https://gmrc.wudrm.com/manifest/$GID|curl/7.88.1"; do
    name="${entry%%|*}"
    url="$(echo "$entry" | cut -d'|' -f2)"
    ua="$(echo "$entry" | cut -d'|' -f3)"
    out="$TMP/code-$name.txt"
    http=$(get "$out" "$url" "$ua")
    code=""
    if [ "$http" = "200" ]; then
        body=$(tr -d "[:space:]" < "$out")
        case "$body" in
            ''|*[!0-9]*) code=$(json_code "$out") ;;
            *) code="$body" ;;
        esac
    fi
    printf '[%s] %-12s http=%s code=%s' "$i" "$name" "$http" "${code:-none}"
    if [ -z "$code" ] && [ -s "$out" ]; then printf '  body: %s' "$(preview "$out")"; fi
    printf '\n'
    if [ -z "$MRC" ] && [ -n "$code" ]; then MRC="$code"; MRC_NAME="$name"; fi
    i=$((i + 1))
done

if [ -z "$MRC" ]; then
    printf '\nNo request code answered. Free Sources would fall through to the next route.\n'
    exit 0
fi
printf '\nFirst code: %s (%s)\n' "$MRC" "$MRC_NAME"

# ── 5. redeem the code on Valve's CDN ───────────────────────────────────────
get "$TMP/directory.json" 'https://api.steampowered.com/IContentServerDirectoryService/GetServersForSteamPipe/v1/?cell_id=0' "$UA_CDN" >/dev/null
HOSTS=$(node -e 'const fs=require("fs");try{const j=JSON.parse(fs.readFileSync(process.argv[1],"utf8"));for(const s of (j.response.servers||[]).slice(0,4))console.log(s.host)}catch(e){}' "$TMP/directory.json" 2>/dev/null)
[ -n "$HOSTS" ] || HOSTS="client-download.steamcontent.com"
printf 'cdn hosts: %s\n' "$(echo "$HOSTS" | tr '\n' ' ')"

win=""
for host in $HOSTS; do
    http=$(get "$TMP/manifest.zip" "https://$host/depot/$DEP/manifest/$GID/5/$MRC" "$UA_CDN" 25)
    bytes=$(size_of "$TMP/manifest.zip")
    printf 'cdn %-42s http=%s bytes=%s\n' "$host" "$http" "$bytes"
    if [ "$http" = "200" ] && [ "$bytes" -gt 100 ]; then
        node tools/unzip-member.js "$TMP/manifest.zip" "$TMP/cdn.manifest" || continue
        verdict=$(identity "$TMP/cdn.manifest")
        printf 'identity=%s' "$verdict"
        if [ "$verdict" = "ok" ]; then
            win="$host"
            printf '  <- Free Sources winner: free/%s\n' "$MRC_NAME"
        fi
        printf '\n'
        break
    fi
done

if [ -z "$win" ]; then printf '\nCDN never produced a usable manifest; that route is a miss.\n'; fi
printf '\nArtifacts in %s/. Delete with: rm -rf %s\n' "$TMP" "$TMP"
