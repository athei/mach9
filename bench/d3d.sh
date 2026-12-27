#!/bin/bash
# d3d.sh [<bundle>] --prefix <dir> --out <dir> --seconds <n> [--trees <a>,<b>]
#     [--rounds <n>] [--runs <n>] [--drop <first>,<last>] [--exe <name.exe>]
#     [--limit <seconds>] [--skip <seconds>] [--part <seconds>]
#     [--old <bundle> --old-prefix <dir>]
#     [--record <file> --name <program> --api <api> --noise <dir>...]
#     -- <program> [<argument>...]:
# run a Direct3D benchmark in turns on two dxgi trees of one bundle (by
# default dist/wine), or on two bundles, and print the frame rates of each run
# and a table of the two sides. The table's last column has the median of the
# rounds' ratios, one ratio per pair of runs.
#
# - --trees names the two trees, as values of the compatdb key dxgi (by default
#   dxmt-vkd3d,dxmt-mullion, which differ in D3D12 alone). The same tree twice,
#   such as dxmt-vkd3d,dxmt-vkd3d, gives the noise of the comparison. A bundle
#   without lib/wine/d3d12/mullion calls its trees dxmt and mullion.
# - --old compares two bundles: the first tree runs from that bundle and the
#   second from <bundle>, such as --trees dxmt-mullion,dxmt-mullion for two
#   versions of Mullion. It needs --trees and --old-prefix, the prefix of the old
#   bundle: with one prefix for both, Wine would update it at every start.
# - <program> starts in the current directory, in the prefix --prefix names,
#   which has to exist and must not be in use, and has to end by itself;
#   --limit (by default 600) stops a run that does not. --exe names the
#   process that draws when it is not <program>, for a program that has a
#   launcher. A rule in WINE_COMPATDB gives that process alone its tree, and a
#   run whose log does not show the tree stops the script. The window that
#   showed the most frames is measured, so check the size in the run's line: a
#   launcher that draws for long can be the one. Runs of different sizes give
#   no table.
# - The last --seconds of each run count, which leaves out the loading. Take
#   a little less than the benchmark itself lasts. The benchmark has to last
#   a fixed time, or the slower tree's window starts at a later scene.
# - --skip counts the --seconds from that many seconds after the first frame
#   instead, and --limit then ends the program without an error. It measures a
#   part of a long benchmark whose camera follows the time. Skip more than the
#   slowest loading takes, and set --limit above both and the start.
# - --part is for a program with menus or a long loading before its benchmark,
#   which lasts that many seconds: --skip then counts from the benchmark's start.
#   The run's log has to name the benchmark's process and times, as d3d.pl
#   describes; a run without them, of another length, or that reaches --limit is
#   an error. A run's line ends with the length.
# - Each side has shader caches of its own in <out>/cache/<side>: vkd3d-proton's,
#   Mesa's, DXMT's and Mullion's. By default DXMT and Mullion keep theirs per
#   program for all bundles, and Mullion deletes those of another build, so an
#   old bundle would start without one in every round.
# - Metal's own cache cannot be moved. DXMT's dxgi.dll puts it into
#   app.mach9/dxmt/<exe>/com.apple.metal of the user's cache directory, also for
#   dxmt-mullion, and that of the tree mullion into app.mach9/mullion/<exe>. It
#   finds code by its content, so bundles can share it.
# - Each side first runs once outside the table. That run says whether the side's
#   caches in <out> and Metal's were empty or warm. Delete both to measure an
#   empty one again.
# - Then come --rounds rounds (by default 6) of one run per tree, in the order
#   a b, b a, b a, a b, and so on. The GPU's clock falls under load, by a
#   quarter within 75 s, so a run is only comparable with its neighbours:
#   take rounds in twos, and compare trees within one call. For the same reason
#   each call starts with one run that does not count. A run's line and the table
#   have the GPU's mean performance state (gpu-state.c), which shows it.
# - Each run's line ends with the cores other processes used meanwhile. A call
#   they disturbed is repeated with --drop: it sets the rounds <first> to
#   <last> aside (<run>.dropped), and the call makes them again.
# - The numbers come from the frames macOS records for every Metal layer
#   (metalperftrace(1), macOS 27), so both trees and every program are
#   measured the same way and nothing draws over the program. The slowest 1 %
#   needs settings that keep the program below the display's refresh rate;
#   d3d.pl says why and how the numbers are made.
#
# --record adds the comparison to a table of results, one line per tree, for
# d3d.pl history. The call has to be the one that made the comparison, with
# the default tree as the first of --trees, without --old, and with all its
# --rounds; its runs are there, so it starts nothing. --name is the program with
# its version ("Godot 4.8 tps-demo"), --api the API it draws with, and each
# --noise the --out of a comparison of the default tree with itself. d3d.pl says
# what it refuses.
#
# <out> gets, per run, the log (<run>.log), the trace (<run>.trace), the use
# of the processors (<run>.load), the GPU's performance states (<run>.gpu) and
# the numbers (<run>.json). It belongs to
# one comparison (setup) on one Mac, macOS and Wine (about). A run whose
# numbers are there already is not repeated, so the same call with more
# --rounds goes on with a comparison: --rounds 0 makes only the first runs,
# --rounds 1 adds one round, and so on. --runs ends a call after that many new
# runs, without the table while runs are missing; the run that does not count
# comes on top. The caller's WINE*, FEX_*, VK_*, VKD3D_*, DXMT_*, MULLION_*,
# MESA_*, MTL_*, METAL_*, GST_* and DYLD_* variables are dropped. The exit
# status is 0, 1 when a run fails, or 2 for wrong arguments or a prefix in use.
set -eo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")/../bin" && pwd)"
# shellcheck source=../bin/lib/profile.sh
. "$SCRIPT_DIR/lib/profile.sh"

usage() {
    echo "Usage: $0 [<bundle>] --prefix <dir> --out <dir> --seconds <n> [--trees <a>,<b>]"
    echo "       [--rounds <n>] [--runs <n>] [--drop <first>,<last>] [--exe <name.exe>]"
    echo "       [--limit <seconds>] [--skip <seconds>] [--part <seconds>]"
    echo "       [--old <bundle> --old-prefix <dir>]"
    echo "       [--record <file> --name <program> --api <api> --noise <dir>...]"
    echo "       -- <program> [<argument>...]"
    exit 2
}

wine="$BUNDLE_DEST/wine"
prefix="" out="" seconds="" trees="" old="" old_prefix="" rounds=6 runs="" drop="" exe="" limit=600 skip="" part=""
record="" name="" api="" noise=()
if [ $# -gt 0 ] && [ "${1#-}" = "$1" ]; then
    wine="$1"
    shift
fi
while [ $# -gt 0 ] && [ "$1" != -- ]; do
    [ $# -gt 1 ] || usage
    case "$1" in
        --prefix) prefix="$2" ;;
        --out) out="$2" ;;
        --seconds) seconds="$2" ;;
        --trees) trees="$2" ;;
        --old) old="$2" ;;
        --old-prefix) old_prefix="$2" ;;
        --rounds) rounds="$2" ;;
        --runs) runs="$2" ;;
        --drop) drop="$2" ;;
        --exe) exe="$2" ;;
        --limit) limit="$2" ;;
        --skip) skip="$2" ;;
        --part) part="$2" ;;
        --record) record="$2" ;;
        --name) name="$2" ;;
        --api) api="$2" ;;
        --noise) noise+=("$2") ;;
        *) usage ;;
    esac
    shift 2
done
[ $# -gt 1 ] && [ -n "$prefix" ] && [ -n "$out" ] && [ -n "$seconds" ] || usage
shift
case "$rounds$runs$limit$seconds$skip$part" in *[!0-9]*) usage ;; esac
case "${old:+x}${old_prefix:+x}" in x) usage ;; esac
[ -z "$old" ] || [ -n "$trees" ] || usage
if [ -z "$trees" ]; then
    trees=dxmt-vkd3d,dxmt-mullion
    [ -e "$wine/lib/wine/d3d12/mullion" ] || trees=dxmt,mullion
fi
case "$trees" in *,*,*|,*|*,) usage ;; *,*) ;; *) usage ;; esac
a="${trees%,*}" b="${trees#*,}"
[ -z "$part" ] || skip="${skip:-0}"
case "$drop" in "") ;; *,*,*|,*|*,|*[!0-9,]*) usage ;; *,*) ;; *) usage ;; esac
if [ -n "$record" ]; then
    [ -n "$name" ] && [ -n "$api" ] && [ "${#noise[@]}" -gt 0 ] && [ "$rounds" -gt 0 ] && [ -z "$old" ] || usage
elif [ -n "$name$api" ] || [ "${#noise[@]}" -gt 0 ]; then
    usage
fi
if [ -z "$exe" ]; then
    exe="${1##*/}"
    exe="${exe##*\\}"
fi
# check <bundle> <prefix> <tree>: end the script when the bundle, the tree in it
# or the prefix is missing.
check() {
    local lib="$1/lib/wine" f dirs=()
    case "$3" in
        dxmt-vkd3d|dxmt-mullion) dirs=("$lib/dxgi/dxmt" "$lib/d3d12/mullion") ;;
        *) dirs=("$lib/dxgi/$3") ;;
    esac
    for f in "$1/bin/wine" "$lib/tests/COMPONENTS" "$lib/tests/VERSION" "${dirs[@]}" "$2/system.reg"; do
        if [ ! -e "$f" ]; then
            echo "Error: $f is missing"
            exit 2
        fi
    done
    if [ "$3" = dxmt ] && [ -e "$lib/d3d12/mullion" ]; then
        echo "Error: $1 calls this tree dxmt-vkd3d"
        exit 2
    fi
}
check "${old:-$wine}" "${old_prefix:-$prefix}" "$a"
check "$wine" "$prefix" "$b"
wine="$(cd "$wine" && pwd)"
prefix="$(cd "$prefix" && pwd)"
[ -z "$old" ] || old="$(cd "$old" && pwd)"
[ -z "$old" ] || old_prefix="$(cd "$old_prefix" && pwd)"
if [ "$old_prefix" = "$prefix" ]; then
    echo "Error: each bundle needs a prefix of its own"
    exit 2
fi
components="$wine/lib/wine/tests/COMPONENTS" version="$wine/lib/wine/tests/VERSION"
label_a="${old:+old-}$a"
mkdir -p "$out/cache/$label_a" "$out/cache/$b"
out="$(cd "$out" && pwd)"
setup="$(printf '%s\n' "$trees" "$seconds" "$skip${part:+ of $part}" "$exe" "$@"; cat "$components"
    [ -z "$old" ] || sed 's/^/old /' "$old/lib/wine/tests/VERSION" "$old/lib/wine/tests/COMPONENTS")"
if [ -e "$out/setup" ] && [ "$setup" != "$(cat "$out/setup")" ]; then
    echo "Error: $out holds a comparison of something else"
    exit 2
fi
echo "$setup" > "$out/setup"
about="$(perl "$REPO_DIR/bench/d3d.pl" about "$version")"
if [ -e "$out/about" ] && [ "$about" != "$(cat "$out/about")" ]; then
    echo "Error: $out holds runs of another Wine, Mac or macOS"
    exit 2
fi
echo "$about" > "$out/about"

clean=(env)
for var in $(compgen -e | grep -E '^(WINE|FEX_|VK_|VKD3D_|DXMT_|MULLION_|MESA_|MTL_|METAL_|GST_|DYLD_)'); do
    clean+=(-u "$var")
done

# use <a|b>: the tree, the bundle, the prefix and the name of a side's runs.
use() {
    tree="$b" label="$b" bundle="$wine" home="$prefix"
    [ "$1" = b ] || tree="$a" label="$label_a"
    [ "$1" = b ] || [ -z "$old" ] || bundle="$old" home="$old_prefix"
}

# server <option>: wineserver of the side in use.
server() {
    "${clean[@]}" WINEPREFIX="$home" "$bundle/bin/wineserver" "$1"
}

# free_prefix: whether no session uses the prefix. wineserver -w waits for one
# to end; the seconds cover one that is just ending.
free_prefix() {
    perl -e 'alarm shift; exec @ARGV' 10 "${clean[@]}" WINEPREFIX="$home" "$bundle/bin/wineserver" -w
}

load="" gpu=""
# end_session: end the prefix's session and the run's records of the machine.
end_session() {
    if [ -n "$load" ]; then
        kill "$load" "$gpu" || true
        wait "$load" "$gpu" || true
        load="" gpu=""
    fi 2>/dev/null
    server -k 2>/dev/null || true
    server -w
}

# run <run> <a|b> <program> [<argument>...]: one run of a side in a session of
# its own, then its line. <run> names its files.
run() {
    local run="$1" start cause status=0
    use "$2"
    shift 2
    if ! free_prefix 2>/dev/null; then
        echo "Error: $home is in use"
        exit 2
    fi
    rm -rf "$out/$run.trace" "$out/$run.log" "$out/$run.load" "$out/$run.gpu"
    trap end_session EXIT
    perl "$REPO_DIR/bench/d3d.pl" load "$out/$run.load" "$home" &
    load=$!
    "$out/gpu-state" 1 > "$out/$run.gpu" &
    gpu=$!
    start=$(date +%s)
    # The alarm ends only the first process, so the prefix's wineserver ends
    # the session after each run. Without METAL_PERFORMANCE_PER_FRAME_SIGNPOSTS
    # the trace has the counters but no frame times. Mullion must not empty the
    # Metal caches of the user's programs past its limit.
    perl -e 'alarm shift; exec @ARGV or die "$ARGV[0]: $!\n"' "$limit" \
        "${clean[@]}" WINEPREFIX="$home" WINEDEBUG=-all WINE_COMPATDB="exe=$exe;dxgi=$tree" \
        VKD3D_SHADER_CACHE_PATH="$out/cache/$label" MESA_SHADER_CACHE_DIR="$out/cache/$label" \
        DXMT_SHADER_CACHE_PATH="$out/cache/$label/dxmt" MULLION_SHADER_CACHE_PATH="$out/cache/$label/mullion" \
        MULLION_METAL_CACHE_LIMIT=0 METAL_PERFORMANCE_PER_FRAME_SIGNPOSTS=1 \
        "$bundle/bin/wine" "$@" > "$out/$run.log" 2>&1 || status=$?
    end_session
    trap - EXIT
    # The alarm ends a program with status 142.
    cause="status $status"
    [ "$status" -ne 142 ] || cause="the limit of $limit s"
    if [ "$status" -ne 0 ] && { [ -z "$skip" ] || [ -n "$part" ] || [ "$status" -ne 142 ]; }; then
        echo "Error: $run ended with $cause; see $out/$run.log"
        exit 1
    fi
    if ! grep -A1 -F "compatdb: $exe [" "$out/$run.log" | grep -qF "dxgi = $tree (from "; then
        echo "Error: $run: $exe did not run on the $tree tree, and the run ended with $cause; see $out/$run.log"
        exit 1
    fi
    metalperftrace collect --start "@$start" --prefix "$run" "$out/$run.trace" > /dev/null || exit 1
    perl "$REPO_DIR/bench/d3d.pl" frames "$out/$run.trace" "$seconds" "$out/$run.json" ${skip:+"$skip"} ${part:+"$part"} || exit 1
    perl "$REPO_DIR/bench/d3d.pl" run "$run" "$out/$run.json" || exit 1
}

xcrun clang -std=c11 -O2 -Wall -Wextra -o "$out/gpu-state" "$REPO_DIR/bench/gpu-state.c" \
    -framework CoreFoundation -lIOReport

made=0
# count <run> <a|b> <program> [<argument>...]: a run of the comparison, unless
# its numbers are there. The first one of a call has a run before it that does
# not count.
count() {
    local run="$1"
    [ ! -e "$out/$run.json" ] || return 0
    if [ -n "$runs" ] && [ "$made" -ge "$runs" ]; then
        exit 0
    fi
    case "$made$run" in 0a*|0b*) rm -f "$out/warm-up.json"; run warm-up "${@:2}" ;; esac
    run "$@"
    made=$((made + 1))
}

pins='^(mesa|dxmt|vkd3d-proton|mullion|fex)='
grep -E "$pins" "$components" | sed 's/^/d3d: bundle /'
[ -z "$old" ] || grep -E "$pins" "$old/lib/wine/tests/COMPONENTS" | sed 's/^/d3d: old bundle /'
if [ -n "$drop" ]; then
    for ((round = ${drop%,*}; round <= ${drop#*,}; round++)); do
        for run in "a$round" "b$round"; do
            [ ! -e "$out/$run.json" ] || mv "$out/$run.json" "$out/$run.dropped"
        done
    done
    echo "d3d: dropped rounds ${drop%,*} to ${drop#*,}"
fi
# state <dir>: whether a cache directory has files.
state() {
    if [ -n "$(ls -A "$1" 2>/dev/null)" ]; then echo warm; else echo empty; fi
}
cache="$(getconf DARWIN_USER_CACHE_DIR)app.mach9"
for side in a b; do
    use "$side"
    [ ! -e "$out/first-$label.json" ] || continue
    case "$tree" in
        dxmt*) metal="$(state "$cache/dxmt/$exe/com.apple.metal")" ;;
        mullion) metal="$(state "$cache/mullion/$exe/com.apple.metal")" ;;
        *) metal=unknown ;;
    esac
    echo "d3d: first run on $label, caches in <out> $(state "$out/cache/$label"), Metal's $metal"
    count "first-$label" "$side" "$@"
done
for ((round = 1; round <= rounds; round++)); do
    if [ $((round / 2 % 2)) -eq 0 ]; then
        count "a$round" a "$@"
        count "b$round" b "$@"
    else
        count "b$round" b "$@"
        count "a$round" a "$@"
    fi
done
[ "$rounds" -eq 0 ] || perl "$REPO_DIR/bench/d3d.pl" table "$label_a" "$b" "$rounds" "$out"
[ -z "$record" ] || perl "$REPO_DIR/bench/d3d.pl" record "$record" "$name" "$api" "$rounds" "$out" "${noise[@]}"
