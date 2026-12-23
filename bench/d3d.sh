#!/bin/bash
# d3d.sh [<bundle>] --prefix <dir> --out <dir> --seconds <n> [--trees <a>,<b>]
#     [--rounds <n>] [--runs <n>] [--drop <first>,<last>] [--exe <name.exe>]
#     [--limit <seconds>] [--skip <seconds>] [--part <seconds>]
#     [--record <file> --name <program> --api <api> --noise <dir> --noise <dir>]
#     -- <program> [<argument>...]:
# run a Direct3D benchmark in turns on two dxgi trees of one bundle (by
# default dist/wine) and print the frame rates of each run and a table of
# the two trees. The table's last column has the median of the rounds'
# ratios, one ratio per pair of runs.
#
# - --trees names the two trees (by default dxmt,mullion). The same tree
#   twice, such as dxmt,dxmt, gives the noise of the comparison.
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
# - Each tree first runs once outside the table. That run says whether each of
#   the tree's two shader caches of the program was empty or warm. Both trees
#   keep one, Metal's included, in app.mach9/<tree>/<exe> of the user's cache
#   directory, and vkd3d-proton and Mesa keep one in <out>/cache/<tree>.
#   Delete both to measure an empty one again.
# - Then come --rounds rounds (by default 6) of one run per tree, in the order
#   a b, b a, b a, a b, and so on. The GPU's clock falls under load, by a
#   quarter within 75 s, so a run is only comparable with its neighbours:
#   take rounds in twos, and compare trees within one call. For the same reason
#   each call starts with one run that does not count.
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
# --trees dxmt,<tree> and all its --rounds; its runs are there, so it starts
# nothing. --name is the program with its version ("GravityMark 1.89"), --api
# the API it draws with, and the two --noise are the --out of two comparisons
# of dxmt with itself. d3d.pl says what it refuses.
#
# <out> gets, per run, the log (<run>.log), the trace (<run>.trace), the use
# of the processors (<run>.load) and the numbers (<run>.json). It belongs to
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
    echo "       [--record <file> --name <program> --api <api> --noise <dir> --noise <dir>]"
    echo "       -- <program> [<argument>...]"
    exit 2
}

wine="$BUNDLE_DEST/wine"
prefix="" out="" seconds="" trees=dxmt,mullion rounds=6 runs="" drop="" exe="" limit=600 skip="" part=""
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
case "$trees" in *,*,*|,*|*,) usage ;; *,*) ;; *) usage ;; esac
a="${trees%,*}" b="${trees#*,}"
[ -z "$part" ] || skip="${skip:-0}"
case "$drop" in "") ;; *,*,*|,*|*,|*[!0-9,]*) usage ;; *,*) ;; *) usage ;; esac
if [ -n "$record" ]; then
    [ -n "$name" ] && [ -n "$api" ] && [ "${#noise[@]}" -eq 2 ] && [ "$rounds" -gt 0 ] || usage
elif [ -n "$name$api" ] || [ "${#noise[@]}" -gt 0 ]; then
    usage
fi
if [ -z "$exe" ]; then
    exe="${1##*/}"
    exe="${exe##*\\}"
fi
components="$wine/lib/wine/tests/COMPONENTS" version="$wine/lib/wine/tests/VERSION"
for f in "$wine/bin/wine" "$components" "$version" "$wine/lib/wine/dxgi/$a" "$wine/lib/wine/dxgi/$b" "$prefix/system.reg"; do
    if [ ! -e "$f" ]; then
        echo "Error: $f is missing"
        exit 2
    fi
done
wine="$(cd "$wine" && pwd)"
prefix="$(cd "$prefix" && pwd)"
mkdir -p "$out/cache/$a" "$out/cache/$b"
out="$(cd "$out" && pwd)"
setup="$(printf '%s\n' "$trees" "$seconds" "$skip${part:+ of $part}" "$exe" "$@"; cat "$components")"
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
clean+=(WINEPREFIX="$prefix")

# free_prefix: whether no session uses the prefix. wineserver -w waits for one
# to end; the seconds cover one that is just ending.
free_prefix() {
    perl -e 'alarm shift; exec @ARGV' 10 "${clean[@]}" "$wine/bin/wineserver" -w
}

load=""
# end_session: end the prefix's session and the run's load record.
end_session() {
    if [ -n "$load" ]; then
        kill "$load" || true
        wait "$load" || true
        load=""
    fi 2>/dev/null
    "${clean[@]}" "$wine/bin/wineserver" -k 2>/dev/null || true
    "${clean[@]}" "$wine/bin/wineserver" -w
}

# run <run> <tree> <program> [<argument>...]: one run in a session of its
# own, then its line. <run> names its files.
run() {
    local run="$1" tree="$2" start cause status=0
    shift 2
    if ! free_prefix 2>/dev/null; then
        echo "Error: $prefix is in use"
        exit 2
    fi
    rm -rf "$out/$run.trace" "$out/$run.log" "$out/$run.load"
    trap end_session EXIT
    perl "$REPO_DIR/bench/d3d.pl" load "$out/$run.load" "$prefix" &
    load=$!
    start=$(date +%s)
    # The alarm ends only the first process, so the prefix's wineserver ends
    # the session after each run. Without METAL_PERFORMANCE_PER_FRAME_SIGNPOSTS
    # the trace has the counters but no frame times.
    perl -e 'alarm shift; exec @ARGV or die "$ARGV[0]: $!\n"' "$limit" \
        "${clean[@]}" WINEDEBUG=-all WINE_COMPATDB="exe=$exe;dxgi=$tree" \
        VKD3D_SHADER_CACHE_PATH="$out/cache/$tree" MESA_SHADER_CACHE_DIR="$out/cache/$tree" \
        METAL_PERFORMANCE_PER_FRAME_SIGNPOSTS=1 \
        "$wine/bin/wine" "$@" > "$out/$run.log" 2>&1 || status=$?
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

made=0
# count <run> <tree> <program> [<argument>...]: a run of the comparison, unless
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

grep -E '^(mesa|dxmt|vkd3d-proton|mullion|fex)=' "$components" | sed 's/^/d3d: bundle /'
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
for tree in "$a" "$b"; do
    [ ! -e "$out/first-$tree.json" ] || continue
    echo "d3d: first run on $tree, cache in app.mach9 $(state "$cache/$tree/$exe"), in <out> $(state "$out/cache/$tree")"
    count "first-$tree" "$tree" "$@"
done
for ((round = 1; round <= rounds; round++)); do
    if [ $((round / 2 % 2)) -eq 0 ]; then
        count "a$round" "$a" "$@"
        count "b$round" "$b" "$@"
    else
        count "b$round" "$b" "$@"
        count "a$round" "$a" "$@"
    fi
done
[ "$rounds" -eq 0 ] || perl "$REPO_DIR/bench/d3d.pl" table "$a" "$b" "$rounds" "$out"
[ -z "$record" ] || perl "$REPO_DIR/bench/d3d.pl" record "$record" "$name" "$api" "$rounds" "$out" "${noise[@]}"
