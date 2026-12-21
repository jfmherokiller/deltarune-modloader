#!/usr/bin/env bash
# dr_game.sh - run DELTARUNE under Proton without the Steam client, for in-game tests.
#
#   scripts/dr_game.sh start [args]   launch DELTARUNE.exe (background, output in $DR_OUT); args go
#                                     to the game. Starting a chapter directly (`-game ...`) is not
#                                     reliable (the game often exits within a minute): start the
#                                     launcher and pick the chapter with `key z z`
#   scripts/dr_game.sh key <keys...>  send xdotool keys to the game window (e.g. Return, Down, z)
#   scripts/dr_game.sh shot <file>    screenshot the game window (ImageMagick `import`)
#   scripts/dr_game.sh pids           list the running DELTARUNE.exe processes
#   scripts/dr_game.sh stop           kill the game and the prefix's wineserver
#
# Only one game instance at a time: `start` refuses when DELTARUNE.exe already runs, and holds
# $DR_LOCK (flock) for as long as the game runs so other test runners can wait on it.
#
# Environment (defaults are found through Steam's libraryfolders.vdf):
#   DR_HEADLESS   1 = run inside gamescope --backend headless (no window; use the automation channel)
#   DR_GAME_DIR   game folder (…/steamapps/common/DELTARUNE)
#   DR_PROTON     the `proton` script (default: newest under compatibilitytools.d)
#   DR_OUT        Proton stdout/stderr log (default: $TMPDIR/dr_proton.out)
#   DR_LOCK       lock file (default: $TMPDIR/deltarune_game.lock)
set -u
APPID=1671210
TMP=${TMPDIR:-/tmp}
DR_OUT=${DR_OUT:-$TMP/dr_proton.out}
DR_LOCK=${DR_LOCK:-$TMP/deltarune_game.lock}

steam_libs() {
    for root in "$HOME/.local/share/Steam" "$HOME/.steam/steam"; do
        [[ -f $root/steamapps/libraryfolders.vdf ]] &&
            sed -n 's/^[[:space:]]*"path"[[:space:]]*"\(.*\)"/\1/p' "$root/steamapps/libraryfolders.vdf"
    done | awk '!seen[$0]++'
}
library() {
    if [[ -n ${DR_GAME_DIR:-} ]]; then dirname "$(dirname "$(dirname "$DR_GAME_DIR")")"; return; fi
    while read -r lib; do
        [[ -f $lib/steamapps/appmanifest_$APPID.acf ]] && { echo "$lib"; return; }
    done < <(steam_libs)
    echo "DELTARUNE not found in Steam libraries; set DR_GAME_DIR" >&2; exit 1
}
LIB=$(library)
GAME=${DR_GAME_DIR:-$LIB/steamapps/common/DELTARUNE}
PFX=$LIB/steamapps/compatdata/$APPID
proton() {
    if [[ -n ${DR_PROTON:-} ]]; then echo "$DR_PROTON"; return; fi
    ls -td "$HOME"/.local/share/Steam/compatibilitytools.d/*/proton \
        /usr/share/steam/compatibilitytools.d/*/proton 2>/dev/null | head -1
}
pids() { pgrep -f 'DELTARUNE\.exe' | while read -r p; do
    [[ $(tr '\0' ' ' < /proc/$p/cmdline 2>/dev/null) == *DELTARUNE.exe* ]] &&
        ! grep -qE '^(kate|dolphin|grep|bash|sh|zsh|fish)$' /proc/$p/comm && echo "$p"; done; }
window() { xdotool search --name '^DELTARUNE' 2>/dev/null | tail -1; }

case ${1:-} in
start)
    shift
    [[ -n $(pids) ]] && { echo "DELTARUNE is already running: $(pids | xargs)" >&2; exit 1; }
    P=$(proton); [[ -x $P ]] || { echo "proton not found; set DR_PROTON" >&2; exit 1; }
    # DR_HEADLESS=1: no window at all (gamescope's headless backend). `key`/`shot` need a window;
    # drive a headless game through the automation channel (RUNNER_AUTOMATION=1) instead.
    HEADLESS=()
    [[ ${DR_HEADLESS:-0} == 1 ]] && HEADLESS=(gamescope --backend headless -w 640 -h 480 --)
    cd "$GAME" || exit 1
    # flock is held by the backgrounded subshell until Proton returns (the game has exited).
    (
        flock -n 9 || { echo "lock $DR_LOCK is held by another test run" >&2; exit 1; }
        STEAM_COMPAT_DATA_PATH=$PFX STEAM_COMPAT_CLIENT_INSTALL_PATH=$HOME/.local/share/Steam \
        SteamAppId=$APPID SteamGameId=$APPID WINEDLLOVERRIDES="version=n,b" \
            ${HEADLESS[@]+"${HEADLESS[@]}"} "$P" run "$GAME/DELTARUNE.exe" "$@" > "$DR_OUT" 2>&1
        # The launcher exits on a chapter change; keep the lock while any chapter process runs.
        while [[ -n $(pids) ]]; do sleep 1; done
    ) 9> "$DR_LOCK" &
    echo "started (proton: $P, game: $GAME, log: $DR_OUT)"
    ;;
key)
    shift; W=$(window); [[ -n $W ]] || { echo "no DELTARUNE window" >&2; exit 1; }
    xdotool windowactivate --sync "$W" 2>/dev/null
    for k in "$@"; do
        # Hold each key briefly: GameMaker samples keyboard state once per frame.
        xdotool keydown --window "$W" "$k"; sleep 0.12; xdotool keyup --window "$W" "$k"; sleep 0.25
    done
    ;;
shot)
    W=$(window); [[ -n $W ]] || { echo "no DELTARUNE window" >&2; exit 1; }
    import -window "$W" "${2:?output file}" && echo "$2"
    ;;
pids) pids ;;
stop)
    for p in $(pids); do kill "$p" 2>/dev/null; done
    sleep 3
    for p in $(pids); do kill -9 "$p" 2>/dev/null; done
    WINEPREFIX=$PFX/pfx "$(dirname "$(proton)")/files/bin/wineserver" -k 2>/dev/null || true
    echo stopped
    ;;
*) sed -n '2,21p' "$0"; exit 2 ;;
esac
