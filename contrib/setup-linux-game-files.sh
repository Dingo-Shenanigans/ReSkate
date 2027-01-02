#!/usr/bin/env bash
# The game build ReSkate needs, downloaded natively on Linux.
#
# The launcher fetches its own copy of skate. (Steam build 25414733) from Steam the first time it
# runs. Under Proton that download dies inside DepotDownloader, in
# System.IO.RandomAccess.WriteAtOffsetAsync, with `Invalid handle` on a .cas file, and the launcher
# only reports the exit code. So on Linux the game is fetched here instead: DepotDownloader's own
# Linux build, the same tool the launcher would run, with the same app, depot and manifest, read
# from launcher.json. Nothing is patched and the launcher is not involved.
#
# Run it once, in a terminal, inside the ReSkate folder. DepotDownloader signs in to Steam itself:
# it shows a QR code to scan with the Steam app, or takes a user name with --username. When the
# download is over, press Play in Steam as usual; the launcher finds the files, checks them and
# skips its own download. Running it again is harmless, and it is what a ReSkate update that moves
# to a new game build needs.
#
# Usage:
#   bash setup-linux-game-files.sh [--dir DIR] [--tools-dir DIR] [--force] [--check] [-- ARGS...]
#
#   --dir        folder holding ReSkateLauncher.exe and launcher.json (default: this script's folder)
#   --tools-dir  where the Linux DepotDownloader is kept, outside the game folder
#                (default: ~/.local/share/reskate-tools)
#   --force      download even if a previous run finished for this game build
#   --check      print what would be downloaded and the command, then stop
#   -- ARGS...   extra DepotDownloader arguments, such as `-- -username YOURNAME`
#
# Needs: bash 4, curl, unzip. Steam has to be online for the sign-in.
set -euo pipefail

GAME_DIR=""
TOOLS_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/reskate-tools"
FORCE=0
CHECK=0
EXTRA=()

# DepotDownloader-linux-x64.zip, sha256 by DepotDownloader version. A version that is missing
# here is refused, not downloaded: the script only runs a downloader it can check against a
# hash pinned in this file. A launcher.json that pins a newer DepotDownloader needs its line
# added here first (the error message says which version).
KNOWN_TOOLS="
3.4.0 a999dec66b4850fc961bd50366696d23c2d0fad7b18790e6a5647b2f19097a53
"

while [ $# -gt 0 ]; do
    case "$1" in
        --dir) GAME_DIR="${2:?missing DIR}"; shift 2 ;;
        --tools-dir) TOOLS_DIR="${2:?missing DIR}"; shift 2 ;;
        --force) FORCE=1; shift ;;
        --check) CHECK=1; shift ;;
        --) shift; EXTRA=("$@"); break ;;
        -h|--help) sed -n '2,27p' "$0"; exit 0 ;;
        *) echo "Unknown argument: $1" >&2; exit 2 ;;
    esac
done

if [ -z "$GAME_DIR" ]; then GAME_DIR="$(cd "$(dirname "$0")" && pwd)"; fi
GAME_DIR="$(cd "$GAME_DIR" && pwd)"

LAUNCHER_JSON="$GAME_DIR/launcher.json"
[ -f "$LAUNCHER_JSON" ] || { echo "error: no launcher.json in $GAME_DIR" >&2; exit 2; }
[ -f "$GAME_DIR/ReSkateLauncher.exe" ] || { echo "error: no ReSkateLauncher.exe in $GAME_DIR" >&2; exit 2; }

# The object that follows "key": in a pretty-printed launcher.json, counting braces.
json_object() {
    awk -v key="\"$2\":" '
        !start && index($0, key) { start = 1 }
        start {
            line = $0
            opened = gsub(/\{/, "{", line)
            closed = gsub(/\}/, "}", line)
            depth += opened - closed
            print
            if (depth == 0 && opened + closed > 0) exit
        }
    ' "$1"
}

json_digits() {  # json_digits <text> <key>: a number, quoted or not
    printf '%s\n' "$1" | grep -o "\"$2\": *\"\?[0-9]\+" | head -1 | grep -o '[0-9]\+$'
}

json_string() {  # json_string <text> <key>
    printf '%s\n' "$1" | grep -o "\"$2\": *\"[^\"]*\"" | head -1 | sed 's/.*"\([^"]*\)"$/\1/'
}

GAME_JSON="$(json_object "$LAUNCHER_JSON" game)"
TOOL_JSON="$(json_object "$LAUNCHER_JSON" depot_downloader)"
APP_ID="$(json_digits "$GAME_JSON" app_id || true)"
DEPOT_ID="$(json_digits "$GAME_JSON" depot_id || true)"
MANIFEST_ID="$(json_digits "$GAME_JSON" manifest_id || true)"
BUILD_ID="$(json_digits "$GAME_JSON" build_id || true)"
TOOL_VERSION="$(json_string "$TOOL_JSON" version || true)"
TOOL_URL="$(json_string "$TOOL_JSON" url || true)"

if [ -z "$APP_ID" ] || [ -z "$DEPOT_ID" ] || [ -z "$MANIFEST_ID" ] || [ -z "$BUILD_ID" ]; then
    echo "error: launcher.json has no complete game block" >&2; exit 2
fi
if [ -z "$TOOL_VERSION" ] || [ -z "$TOOL_URL" ]; then
    echo "error: launcher.json has no complete depot_downloader block" >&2; exit 2
fi
case "$TOOL_URL" in
    *-windows-x64.zip) TOOL_URL="${TOOL_URL%-windows-x64.zip}-linux-x64.zip" ;;
    *) echo "error: the DepotDownloader url in launcher.json is not a windows-x64 zip" >&2; exit 2 ;;
esac

TOOL_DIR="$TOOLS_DIR/DepotDownloader-$TOOL_VERSION"
TOOL="$TOOL_DIR/DepotDownloader"
TOOL_SHA256="$(printf '%s\n' "$KNOWN_TOOLS" | awk -v v="$TOOL_VERSION" '$1 == v {print $2}')"

DOWNLOAD_ARGS=(-app "$APP_ID" -depot "$DEPOT_ID" -manifest "$MANIFEST_ID" -dir "$GAME_DIR"
    -max-downloads 8 -validate)
if [ "${#EXTRA[@]}" -gt 0 ]; then DOWNLOAD_ARGS+=("${EXTRA[@]}"); fi

STAMP="$GAME_DIR/.reskate-prefetch-$MANIFEST_ID"
if [ "$FORCE" -eq 0 ] && [ -f "$STAMP" ] && [ -f "$GAME_DIR/Skate.exe" ]; then
    echo "skate. build $BUILD_ID is already in $GAME_DIR, nothing to download."
    echo "(use --force to download it again)"
    exit 0
fi

if [ "$CHECK" -eq 1 ]; then
    echo "game folder:    $GAME_DIR"
    echo "app / depot:    $APP_ID / $DEPOT_ID"
    echo "manifest:       $MANIFEST_ID (build $BUILD_ID)"
    echo "DepotDownloader $TOOL_VERSION, from $TOOL_URL"
    echo "sha256:         ${TOOL_SHA256:-none pinned for $TOOL_VERSION, the script will refuse to run}"
    echo "command:        $TOOL ${DOWNLOAD_ARGS[*]}"
    exit 0
fi

if [ -z "$TOOL_SHA256" ]; then
    echo "error: no pinned SHA-256 for DepotDownloader $TOOL_VERSION in $0" >&2
    echo "       launcher.json asks for DepotDownloader $TOOL_VERSION, which this script does not" >&2
    echo "       know, so it will not download or run it. Add the version's line to KNOWN_TOOLS:" >&2
    echo >&2
    echo "         $TOOL_VERSION <sha256 of DepotDownloader-linux-x64.zip>" >&2
    echo >&2
    echo "       the hash is the sha256 of the linux-x64 zip in the SteamRE/DepotDownloader release" >&2
    echo "       for $TOOL_VERSION ($TOOL_URL)." >&2
    exit 2
fi

command -v curl >/dev/null || { echo "error: curl is required" >&2; exit 2; }
command -v unzip >/dev/null || { echo "error: unzip is required" >&2; exit 2; }
if [ ! -t 0 ] || [ ! -t 1 ]; then
    echo "error: run this in a terminal: DepotDownloader shows a QR code, or asks for a password." >&2
    exit 2
fi

free_kb="$(df -Pk "$GAME_DIR" | awk 'NR == 2 {print $4}')"
if [ "${free_kb:-0}" -lt 16000000 ]; then
    echo "warning: $((${free_kb:-0} / 1024)) MB free, the game needs about 14 GB" >&2
fi

# 1. DepotDownloader for Linux -------------------------------------------------
# Only a binary unpacked from a zip matching the hash in KNOWN_TOOLS is run, and the unpacked
# binary is checked again on every later run against the hash recorded at unpack time.
TOOL_STAMP="$TOOL_DIR/.sha256"
tool_ok() {
    [ -x "$TOOL" ] && [ -f "$TOOL_STAMP" ] &&
        [ "$(sha256sum "$TOOL" | cut -d' ' -f1)" = "$(cat "$TOOL_STAMP")" ]
}
if ! tool_ok; then
    echo "Downloading DepotDownloader $TOOL_VERSION ..."
    mkdir -p "$TOOL_DIR"
    tmp="$(mktemp)"
    trap 'rm -f "$tmp"' EXIT
    curl -fSL --retry 3 -o "$tmp" "$TOOL_URL"
    got="$(sha256sum "$tmp" | cut -d' ' -f1)"
    if [ "$got" != "$TOOL_SHA256" ]; then
        echo "error: DepotDownloader $TOOL_VERSION does not match its expected hash" >&2
        echo "  expected $TOOL_SHA256" >&2
        echo "  got      $got" >&2
        echo "  Refusing to unpack it. Check $TOOL_URL before changing KNOWN_TOOLS." >&2
        exit 2
    fi
    echo "Verified DepotDownloader against its expected hash."
    rm -rf "$TOOL_DIR"
    unzip -oq "$tmp" -d "$TOOL_DIR"
    [ -x "$TOOL" ] || { echo "error: $TOOL_URL did not contain DepotDownloader" >&2; exit 2; }
    chmod +x "$TOOL"
    sha256sum "$TOOL" | cut -d' ' -f1 > "$TOOL_STAMP"
    rm -f "$tmp"
    trap - EXIT
fi

# 2. The game build ------------------------------------------------------------
echo "Downloading skate. build $BUILD_ID (about 14 GB) into $GAME_DIR ..."
echo "DepotDownloader will ask you to sign in to Steam: scan the QR code with the Steam app."
echo
"$TOOL" "${DOWNLOAD_ARGS[@]}"
echo

[ -f "$GAME_DIR/Skate.exe" ] || { echo "error: Skate.exe is still missing after the download" >&2; exit 2; }
printf 'build %s, manifest %s, %s\n' "$BUILD_ID" "$MANIFEST_ID" "$(date -I)" > "$STAMP"
echo "Done. Press Play on skate. in Steam: the launcher checks the files and skips its own download."
