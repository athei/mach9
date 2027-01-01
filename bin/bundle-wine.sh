#!/bin/bash
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
# ROOT, the layout, the paths and the floor (MACOS_FLOOR, the deployment
# target build-wine.sh builds with, which every Mach-O is checked against).
# shellcheck source=lib/profile.sh
. "$SCRIPT_DIR/lib/profile.sh"
# The Wine tests a full bundle carries (WINE_TESTS).
# shellcheck source=lib/wine-tests.sh
. "$SCRIPT_DIR/lib/wine-tests.sh"
# stage_licenses, for the licence texts Step 4c installs.
# shellcheck source=lib/licenses.sh
. "$SCRIPT_DIR/lib/licenses.sh"
# GIT_SOURCES and published_repo, for the source notice Step 4c writes.
# shellcheck source=lib/sources.sh
. "$SCRIPT_DIR/lib/sources.sh"
# shellcheck source=lib/vkd3d-patches.sh
. "$SCRIPT_DIR/lib/vkd3d-patches.sh"
# loader_bundle_id, the loader's identifier from LOADER_PROFILE.
# shellcheck source=lib/loader.sh
. "$SCRIPT_DIR/lib/loader.sh"
# mullion_d3d12_log_problems, for the smoke test's d3d12.exe runs on dxmt-mullion.
# shellcheck source=lib/smoke-logs.sh
. "$SCRIPT_DIR/lib/smoke-logs.sh"
path_setting CACHE_DIR "$ROOT/cache"
path_setting MINGW_DIR /opt/llvm-mingw

# The pins of every third-party input (MTLD3D_URL/MTLD3D_SHA256 etc.).
# shellcheck source=../pins/redist.env
. "$PINS_DIR/redist.env"
DIST_DIR=""
RUNTIME_ONLY=0
RUNTIME_DEST=""
STRICT_FLOOR=0
WITH_SYMBOLS=0
KEEP_SYMBOLS=0
SKIP_SMOKE=0
ASSUME_YES=0
# Whether wine.app gets a secure timestamp, which needs Apple's timestamp
# server. LOADER_TIMESTAMP=0 signs without one, for an offline local build;
# such a bundle cannot be notarized.
LOADER_TIMESTAMP="${LOADER_TIMESTAMP:-1}"
case "$LOADER_TIMESTAMP" in
    0|1) ;;
    *) echo "Error: LOADER_TIMESTAMP must be 0 or 1, not '$LOADER_TIMESTAMP'"; exit 1 ;;
esac

# `make install` may rebuild any stale targets, including PE modules that need mingw.
if [ -d "$MINGW_DIR/bin" ]; then
    export PATH="$PATH:$MINGW_DIR/bin"
fi

usage() {
    echo "Usage: $0 [--dest <dir>] [--runtime-only | --runtime-dest <dir>] [--strict-floor] [--symbols | --keep-symbols] [--skip-smoke] [--yes]"
    exit 1
}

# --dest names the directory the bundle goes into as <dir>/wine; without it,
# its place in the layout (BUNDLE_DEST in profile.sh). --strict-floor turns a
# Mach-O that needs a newer macOS than MACOS_FLOOR into an error instead of a
# warning, for a CI or release build. The bundled libraries are Homebrew's
# kegs, which a CI build brings to the floor in its Homebrew step
# (bin/ci/brew.sh, docs/internals.md). A local build takes the host's kegs
# as they are, which can be above the floor, and is not distributed, so a
# warning is enough there. For the same reason --strict-floor also refuses a
# source the source notice names at a commit no public repository has, which
# a local build may be and the notice then marks (check_sources_published).
# --symbols keeps the PE files as they were before Step 4e stripped them in
# <dir>/wine-symbols. --yes deletes an existing bundle at <dir>/wine without
# asking first, for a run nobody watches. --keep-symbols skips the stripping
# in Step 4e, so the PE files in the bundle keep their DWARF and COFF
# symbols, for a local bundle that gets debugged or profiled. It excludes
# --symbols, which would have nothing to split off. --runtime-dest also
# writes the runtime-only bundle, the one --runtime-only would write, to
# <dir>/wine: Step 6 copies the finished full bundle there, after the smoke
# test, removes what the full bundle has beyond it and seals the copy's
# wine.app again, so one run and one smoke test give both. The copy has the
# PE files in the state the full bundle has them in, and no wine-symbols of
# its own. It excludes
# --runtime-only. --skip-smoke leaves out the smoke test and the preflight
# checks only it needs, the validation layers and the llvm-mingw compilers,
# for a local deploy of a build that was already tested.
while [ $# -gt 0 ]; do
    case "$1" in
        --dest) [ $# -ge 2 ] || usage; DIST_DIR="$2"; shift 2 ;;
        --runtime-only) RUNTIME_ONLY=1; shift ;;
        --runtime-dest) [ $# -ge 2 ] && [ -n "$2" ] || usage; RUNTIME_DEST="$2"; shift 2 ;;
        --strict-floor) STRICT_FLOOR=1; shift ;;
        --symbols) WITH_SYMBOLS=1; shift ;;
        --keep-symbols) KEEP_SYMBOLS=1; shift ;;
        --skip-smoke) SKIP_SMOKE=1; shift ;;
        --yes) ASSUME_YES=1; shift ;;
        *) usage ;;
    esac
done
if [ "$KEEP_SYMBOLS" -eq 1 ] && [ "$WITH_SYMBOLS" -eq 1 ]; then
    usage
fi
if [ "$RUNTIME_ONLY" -eq 1 ] && [ -n "$RUNTIME_DEST" ]; then
    usage
fi

if [ -z "$DIST_DIR" ]; then
    DIST_DIR="$BUNDLE_DEST"
fi
# One spelling of the directory for every path built from it. The host EGL
# check compares the paths dyld reports for the libraries it loaded, which
# have symlinks resolved and no doubled slashes, with paths under WINE_DIR,
# so a --dest of ".../Resources/" (".../Resources//wine") or one through a
# symlink would fail it. Step 1 also runs make in BUILD_DIR, where a
# relative --dest would name another directory.
DIST_DIR=$(absolute_path "$DIST_DIR")

WINE_DIR="$DIST_DIR/wine"
# The PE files' symbols (Step 4e, with --symbols), next to the bundle and
# never in it.
SYMBOLS_DIR="$DIST_DIR/wine-symbols"
# The loader app and the installed tree inside it at APP_TREE (profile.sh,
# Step 2b). Every Mach-O the bundle ships lies in wine.app, so the app's
# signature seals all of them and one notarization ticket stapled to it
# covers them.
APP_DIR="$WINE_DIR/wine.app"
TREE_DIR="$APP_DIR/$APP_TREE"
unixdir="$WINE_DIR/lib/wine/$UNIX_DIR"
# The certificate of the key Step 4e signs PE files with, in share/wine/certs.
SIGNING_CERT=build-signing.cer
# make install writes the tree under <dest>/<INSTALL_PREFIX>, whose top
# directory (/usr of /usr/local) Step 2 removes once it moved the tree away.
INSTALL_TOP="${INSTALL_PREFIX#/}"
INSTALL_TOP="${INSTALL_TOP%%/*}"
# The runtime-only copy (Step 6, with --runtime-dest), spelled like
# DIST_DIR. Step 0 deletes it and Step 6 fills it, so it must not lie in,
# or hold, a tree the run writes. A stale wine-symbols next to it goes too
# (Step 0). absolute_path keeps the slash of /, hence the %/.
RUNTIME_WINE_DIR=""
RUNTIME_SYMBOLS_DIR=""
if [ -n "$RUNTIME_DEST" ]; then
    RUNTIME_DEST=$(absolute_path "$RUNTIME_DEST")
    RUNTIME_WINE_DIR="${RUNTIME_DEST%/}/wine"
    RUNTIME_SYMBOLS_DIR="${RUNTIME_DEST%/}/wine-symbols"
    for dir in "$WINE_DIR" "$SYMBOLS_DIR" "$DIST_DIR/$INSTALL_TOP"; do
        case "$RUNTIME_WINE_DIR/" in
            "$dir"/*) ;;
            *) case "$dir/" in "$RUNTIME_WINE_DIR"/*) ;; *) continue ;; esac ;;
        esac
        echo "Error: --runtime-dest gives $RUNTIME_WINE_DIR, which overlaps $dir"
        exit 1
    done
fi
# cargo's target directory for compatdb.so: one per checkout of this
# repository, under BUILD_DIR/compatdb, named after the start of the
# SHA-256 of REPO_DIR. cargo identifies a workspace's own packages by their
# path inside the workspace, so two checkouts sharing a target directory
# share their build: cargo takes a build that another checkout made as
# current while the sources it reads are older than it, and the bundle
# would get that checkout's compatdb.so.
COMPATDB_TARGET="$BUILD_DIR/compatdb/$(printf '%s' "$REPO_DIR" | shasum -a 256 | cut -c1-12)"
COMPATDB_BUILD="$COMPATDB_TARGET/$RUST_TARGET/release/libcompatdb.dylib"

TMP_DIR=$(mktemp -d)
cleanup() {
    rm -rf "$TMP_DIR"
}
trap cleanup EXIT

# in_list <word> <list>: succeed when <word> is one of the space-separated
# words in <list>.
in_list() {
    case " $2 " in
        *" $1 "*) return 0 ;;
    esac
    return 1
}

# dxgi_trees <value> <arch-dir>: print the trees a process of <arch-dir>
# searches under the value <value> of the key dxgi (DXGI_VALUES), relative to
# lib/wine, the one searched first first, as compatdb.so prepends them
# (dxgi_trees in compatdb-core's runtime.rs). Mullion's D3D12 is 64-bit only.
dxgi_trees() {
    case "$1:$2" in
        dxmt-mullion:i386-windows|dxmt-vkd3d:*) echo dxgi/dxmt ;;
        dxmt-mullion:*) echo d3d12/mullion dxgi/dxmt ;;
        wined3d:*) echo dxgi/wined3d ;;
        *) echo "Error: no trees for dxgi=$1" >&2; exit 1 ;;
    esac
}

# family_impls <family>: print the trees of <family> (dxgi, d3d12, d3d9 or
# d3d8), in the order a default-dir marker prefers them (DXGI_IMPLS,
# D3D12_IMPLS, D3D9_IMPLS or D3D8_IMPLS).
family_impls() {
    case "$1" in
        dxgi) echo "$DXGI_IMPLS" ;;
        d3d12) echo "$D3D12_IMPLS" ;;
        d3d9) echo "$D3D9_IMPLS" ;;
        d3d8) echo "$D3D8_IMPLS" ;;
        *) echo "Error: no Direct3D family $1" >&2; exit 1 ;;
    esac
}

# family_dlls <family> <arch-dir>: print the name, without .dll, of every DLL
# that a tree of <family> in the bundle has in <arch-dir>, once each, sorted:
# the names the default dir holds markers for.
family_dlls() {
    local impl f
    for impl in $(family_impls "$1"); do
        for f in "$WINE_DIR/lib/wine/$1/$impl/$2"/*.dll; do
            if [ -f "$f" ]; then basename "$f" .dll; fi
        done
    done | sort -u
}

# check_trees_arm64x: exit unless every 64-bit DLL of every Direct3D tree in
# the bundle is ARM64X (pe_is_arm64x), naming each one that is not.
# compatdb.so gives every arch, native ARM64 included, either tree of each
# family, and one default-dir marker serves every tree of a family, so every
# 64-bit name gets a hybrid marker (Step 4, the markers), which x64 and
# native ARM64 processes both accept, and only an ARM64X module behind it
# serves both. An x86_64 or ARM64EC-only build would serve x64 processes
# only. Exits, through pe_is_arm64x, on a DLL llvm-readobj cannot read.
check_trees_arm64x() {
    local family impl f bad=0
    for family in dxgi d3d12 d3d9 d3d8; do
        for impl in $(family_impls "$family"); do
            for f in "$WINE_DIR/lib/wine/$family/$impl/$PE64_DIR"/*.dll; do
                [ -f "$f" ] || continue
                if ! pe_is_arm64x "$f"; then
                    echo "  ERROR: ${f#"$WINE_DIR"/} is not ARM64X (PE machine $(pe_machine "$f"))"
                    bad=1
                fi
            done
        done
    done
    if [ "$bad" -ne 0 ]; then
        echo "Error: every 64-bit DLL of a Direct3D tree has to be ARM64X"
        exit 1
    fi
}

# Timing. time_mark <label> ends the interval of the previous mark and starts
# one for <label>; print_timings lists them all, in order, at the end. Wall
# time in milliseconds, through perl since bash 3.2 has no subsecond clock.
TIMINGS=()
TIMING_LABEL=""
TIMING_START=0
now_ms() {
    perl -MTime::HiRes=time -e 'printf "%d\n", time * 1000'
}
time_mark() {
    local now
    now=$(now_ms)
    if [ -n "$TIMING_LABEL" ]; then
        TIMINGS+=("$((now - TIMING_START))|$TIMING_LABEL")
    fi
    TIMING_LABEL="$1"
    TIMING_START=$now
}
print_timings() {
    local entry total=0
    time_mark ""
    echo "==> Time per step"
    for entry in "${TIMINGS[@]}"; do
        printf '  %8.1fs  %s\n' "$(echo "${entry%%|*}" | awk '{print $1 / 1000}')" "${entry#*|}"
        total=$((total + ${entry%%|*}))
    done
    printf '  %8.1fs  total\n' "$(echo "$total" | awk '{print $1 / 1000}')"
}

# fetch <url> <sha256> [name]: download an artifact into $CACHE_DIR, or reuse
# the cached copy when its checksum still matches the pin. Prints the local
# path. The cached file is named after the URL's last component unless <name>
# is given, which is for URLs that end in a generic name such as LICENSE.
# A cached copy that no longer matches is stale (a bump that kept the file
# name, as mtld3d.tar.xz does) and is replaced. A fresh download that does
# not match is an error, not a retry: either the pin in redist.env is wrong
# or the download is, and both need a human. Downloads land in a .part file
# first, so an interrupted run never leaves a plausible-looking file behind.
fetch() {
    local url="$1" want="$2" name="${3:-}"
    local target got
    [ -n "$name" ] || name=$(basename "$url")
    target="$CACHE_DIR/$name"
    if [ -f "$target" ]; then
        got=$(shasum -a 256 "$target" | cut -d' ' -f1)
        if [ "$got" = "$want" ]; then
            echo "    $name (cached)" >&2
            echo "$target"
            return 0
        fi
        echo "    $name: cached copy does not match redist.env, re-downloading" >&2
        rm -f "$target"
    fi
    echo "    $name (downloading)" >&2
    mkdir -p "$CACHE_DIR"
    curl -fsSL --retry 3 -o "$target.part" "$url"
    got=$(shasum -a 256 "$target.part" | cut -d' ' -f1)
    if [ "$got" != "$want" ]; then
        rm -f "$target.part"
        echo "Error: $name checksum mismatch" >&2
        echo "  expected $want" >&2
        echo "  got      $got" >&2
        echo "  from     $url" >&2
        return 1
    fi
    mv "$target.part" "$target"
    echo "$target"
}

# pe_scan: read NUL-separated paths on stdin and print, for each that is a PE
# image, "<path>\t<symbol table offset>\t<symbol count>" from its COFF
# header, sorted by path. A PE image is an MZ file whose e_lfanew points at a
# PE signature, not only an MZ file: Wine's .fon fonts are MZ files with a
# 16-bit NE header. One perl process reads the headers of every file, rather
# than a few processes per file.
pe_scan() {
    perl -0 -ne '
        chomp;
        my $f = $_;
        open(my $h, "<", $f) or next;
        binmode $h;
        my ($mz, $coff);
        next unless read($h, $mz, 64) == 64 && substr($mz, 0, 2) eq "MZ";
        seek($h, unpack("V", substr($mz, 60, 4)), 0) or next;
        next unless read($h, $coff, 24) == 24 && substr($coff, 0, 4) eq "PE\0\0";
        my ($ptr, $count) = unpack("VV", substr($coff, 12, 8));
        print "$f\t$ptr\t$count\n";
    ' | LC_ALL=C sort
}

# strip_pe <rel>...: strip each PE file <rel> (a path in the bundle) in
# place, as Step 4e describes, keeping the unstripped copy in SYMBOLS_DIR
# with --symbols. Runs in parallel batches under xargs, so it reports
# instead of exiting: an error goes to $STRIP_ERRORS/<n> and leaves the file
# as it was. Prints the path of every file it changed.
strip_pe() {
    local rel f out
    for rel in "$@"; do
        f="$WINE_DIR/$rel"
        out="$STRIP_WORK/$(printf '%s' "$rel" | tr '/' '%')"
        if ! "$MINGW_DIR/bin/llvm-strip" --strip-all -o "$out" "$f" 2>"$out.err" \
            && ! drop_coff_symtab "$f" "$out"; then
            { echo "Error: cannot strip $rel:"; cat "$out.err"; } > "$STRIP_ERRORS/${out##*/}"
            rm -f "$out" "$out.err"
            continue
        fi
        if cmp -s "$f" "$out"; then
            rm -f "$out" "$out.err"
            continue
        fi
        if head -c 128 "$f" | grep -qa "Wine builtin DLL" \
            && ! head -c 128 "$out" | grep -qa "Wine builtin DLL"; then
            echo "Error: stripping $rel lost its builtin marker" > "$STRIP_ERRORS/${out##*/}"
            rm -f "$out" "$out.err"
            continue
        fi
        if [ "$WITH_SYMBOLS" -eq 1 ]; then
            if ! mkdir -p "$SYMBOLS_DIR/$(dirname "$rel")" || ! cp -p "$f" "$SYMBOLS_DIR/$rel"; then
                echo "Error: cannot keep the unstripped $rel in $SYMBOLS_DIR" > "$STRIP_ERRORS/${out##*/}"
                rm -f "$out" "$out.err"
                continue
            fi
        fi
        if ! cp "$out" "$f"; then
            echo "Error: cannot replace $rel with its stripped copy" > "$STRIP_ERRORS/${out##*/}"
            rm -f "$out" "$out.err"
            continue
        fi
        rm -f "$out" "$out.err"
        echo "$rel"
    done
}

# pe_debug_files <file>...: print each of the PE files that has .debug_*
# sections, and "!<file>" for one llvm-objdump cannot read. One llvm-objdump
# reads the whole batch; only when it fails is each file read on its own, to
# tell which one it was.
pe_debug_files() {
    local out f
    if out=$("$MINGW_DIR/bin/llvm-objdump" -h "$@" 2>&1); then
        # fflush: awk block-buffers a redirected stdout, and batches run in
        # parallel under xargs, so unflushed output of two batches tears lines.
        awk '
            /:\tfile format / { cur = $0; sub(/:\tfile format .*/, "", cur); seen = 0; next }
            / \.debug_/ && !seen { print cur; fflush(); seen = 1 }
        ' <<< "$out"
        return 0
    fi
    for f in "$@"; do
        if out=$("$MINGW_DIR/bin/llvm-objdump" -h "$f" 2>&1); then
            if grep -q ' \.debug_' <<< "$out"; then echo "$f"; fi
        else
            echo "!$f"
        fi
    done
}

# coff_symtab <pe-file>: print where the file's COFF symbol table starts,
# its symbol count and where the string table after it ends, as file
# offsets; "0 0 0" when the header points at no table.
coff_symtab() {
    local pe ptr count strings
    pe=$(od -An -tu4 -j60 -N4 "$1" | tr -d ' ')
    ptr=$(od -An -tu4 -j$((pe + 12)) -N4 "$1" | tr -d ' ')
    count=$(od -An -tu4 -j$((pe + 16)) -N4 "$1" | tr -d ' ')
    if [ "$ptr" -eq 0 ] && [ "$count" -eq 0 ]; then
        echo "0 0 0"
        return
    fi
    strings=$(od -An -tu4 -j$((ptr + count * 18)) -N4 "$1" | tr -d ' ')
    echo "$ptr $count $((ptr + count * 18 + ${strings:-0}))"
}

# drop_coff_symtab <pe-file> <out>: write <pe-file> to <out> without its COFF
# symbol table, by cutting the file where the table starts and clearing the
# header's pointer and count. Fails unless the table and its strings end the
# file and the file has no .debug_* sections, which would need llvm-strip.
drop_coff_symtab() {
    local pe ptr count end sections
    read -r ptr count end < <(coff_symtab "$1")
    [ "$ptr" -ne 0 ] && [ "$end" -eq "$(stat -f %z "$1")" ] || return 1
    sections=$("$MINGW_DIR/bin/llvm-objdump" -h "$1" 2>&1) || return 1
    if grep -q ' \.debug_' <<< "$sections"; then
        return 1
    fi
    pe=$(od -An -tu4 -j60 -N4 "$1" | tr -d ' ')
    head -c "$ptr" "$1" > "$2" || return 1
    printf '\0\0\0\0\0\0\0\0' | dd of="$2" bs=1 seek=$((pe + 12)) conv=notrunc 2>/dev/null
}

# The helpers below exit on failure instead of returning a status. Call them
# as plain statements, never inside `if` or before `||`: either would turn
# off set -e for everything they run.

# build_compatdb: build the compatdb crate of the workspace at the root of
# this repository and install it as $unixdir/compatdb.so. profile.sh exports
# MACOSX_DEPLOYMENT_TARGET, which cargo hands to rustc and which takes
# precedence over the same pin in .cargo/config.toml; cargo only reads that
# file from the working directory upward, hence the subshell in the
# repository all the same.
# --locked builds the versions Cargo.lock names, and fails at once when the
# file does not match Cargo.toml instead of rewriting it. The new file is
# copied next to the old one and renamed over it, so a Wine process that has
# the old library mapped keeps a valid mapping instead of a file that changes
# underneath it.
build_compatdb() {
    if ! command -v cargo >/dev/null; then
        echo "Error: cargo not found (compatdb.so needs a Rust toolchain with the"
        echo "$RUST_TARGET target: rustup target add $RUST_TARGET)"
        exit 1
    fi
    if command -v rustup >/dev/null \
        && ! rustup target list --installed | grep -x "$RUST_TARGET" >/dev/null; then
        echo "Error: the Rust target $RUST_TARGET is not installed"
        echo "(rustup target add $RUST_TARGET)"
        exit 1
    fi
    (cd "$REPO_DIR" && CARGO_TARGET_DIR="$COMPATDB_TARGET" \
        cargo build --quiet --release --locked --manifest-path "$REPO_DIR/Cargo.toml" \
            -p compatdb --target "$RUST_TARGET")
    echo "    $UNIX_DIR/compatdb.so"
    cp "$COMPATDB_BUILD" "$unixdir/compatdb.so.new"
    mv -f "$unixdir/compatdb.so.new" "$unixdir/compatdb.so"
}

# check_no_leaks <file>...: report every file whose load commands still
# reference one of LEAK_PREFIXES and set LEAKED=1. Paths that do not exist
# (a glob that matched nothing) are skipped. The caller resets LEAKED and
# acts on it.
check_no_leaks() {
    local f p
    for f in "$@"; do
        [ -e "$f" ] || continue
        for p in $LEAK_PREFIXES; do
            if otool -L "$f" 2>/dev/null | grep "$p" >/dev/null; then
                echo "  ERROR: $(basename "$f") still references $p"
                LEAKED=1
            fi
        done
    done
}

# rpath_entries <dylib>: print the LC_RPATH entries of <dylib>, one per line.
rpath_entries() {
    otool -l "$1" | awk '$1 == "cmd" { r = ($2 == "LC_RPATH") } r && $1 == "path" { print $2 }'
}

# dir_in_bundle <dir>: succeed when <dir> exists and lies inside WINE_DIR,
# with symlinks resolved on both sides.
dir_in_bundle() {
    local dir top
    dir=$(cd "$1" 2>/dev/null && pwd -P) || return 1
    top=$(cd "$WINE_DIR" && pwd -P)
    case "$dir/" in
        "$top"/*) return 0 ;;
    esac
    return 1
}

# rpath_dep_source <dep> <src>: print the file that the @rpath dependency
# <dep> of the library <src> names where <src> is installed, outside the
# bundle: the first <rpath>/<name> that exists for an LC_RPATH entry of
# <src>, with @loader_path read as the directory of <src>, first as it is
# named and then with its symlinks resolved, and otherwise
# DEPS_PREFIX/lib/<name>. An entry dyld cannot read here (@executable_path)
# is skipped. What it prints may not exist; the caller checks.
rpath_dep_source() {
    local name="${1#@rpath/}" src="$2" rp dir cand
    while IFS= read -r rp; do
        case "$rp" in
            @loader_path|@loader_path/*)
                for dir in "$(dirname "$src")" "$(dirname "$(realpath "$src")")"; do
                    cand="$dir${rp#@loader_path}/$name"
                    if [ -f "$cand" ]; then echo "$cand"; return; fi
                done
                ;;
            /*)
                if [ -f "$rp/$name" ]; then echo "$rp/$name"; return; fi
                ;;
        esac
    done < <(rpath_entries "$src")
    echo "$DEPS_PREFIX/lib/$name"
}

# install_keg_licenses <library>...: for each library under DEPS_PREFIX, the
# Homebrew libraries Step 3 copied from where they are installed, copy the
# licence files at the top of its keg (DEPS_PREFIX/Cellar/<formula>/<version>,
# where the library's path leads once its symlinks are resolved) into
# share/licenses/homebrew/<formula>/, once per formula, and add that
# directory to LICENSE_WANT and <formula>:<keg> to NOTICE_KEGS, for the
# source notice (write_source_notice). A formula KEG_PINNED_LICENSES names
# also gets the texts from this repository's licenses/ that its keg lacks,
# with a warning when the keg, without Homebrew's _<n> revision, is at
# another version than the one a text was pinned from. Other paths are
# skipped.
# Exits on a library outside a keg and on a keg without a licence file.
#
# KEG_PINNED_LICENSES, as <formula>:<version>:<file in licenses/>: freetype's
# LICENSE.TXT names docs/FTL.TXT, the licence the bundle uses it under, which
# its keg does not carry, and the FTL asks the distribution's documentation
# for a credit line (freetype-credit.txt); gettext's keg has only gettext's
# GPL-3 COPYING, not the LGPL of its libintl, which the bundle carries for
# libidn2.
KEG_PINNED_LICENSES="freetype:2.15.0:freetype-FTL.TXT freetype:2.15.0:freetype-credit.txt
gettext:1.0:gettext-libintl-COPYING.LIB"
install_keg_licenses() {
    local lib real rest formula version upstream keg dest f found entry pinned done_formulae=""
    for lib in "$@"; do
        case "$lib" in
            "$DEPS_PREFIX"/*) ;;
            *) continue ;;
        esac
        real=$(realpath "$lib")
        rest=${real#"$DEPS_PREFIX/Cellar/"}
        if [ "$rest" = "$real" ] || [ "${rest#*/*/}" = "$rest" ]; then
            echo "Error: $lib is not in a keg under $DEPS_PREFIX/Cellar, where its licence would be"
            exit 1
        fi
        formula=${rest%%/*}
        rest=${rest#*/}
        version=${rest%%/*}
        keg="$DEPS_PREFIX/Cellar/$formula/$version"
        in_list "$formula" "$done_formulae" && continue
        done_formulae="$done_formulae $formula"
        dest="$LICENSES_DIR/homebrew/$formula"
        mkdir -p "$dest"
        found=""
        for f in "$keg"/*; do
            case "$(basename "$f" | tr '[:upper:]' '[:lower:]')" in
                licen[cs]e*|copying*|copyright*|notice*)
                    if [ -f "$f" ] && [ -s "$f" ]; then
                        cp "$f" "$dest/"
                        found="$found $(basename "$f")"
                    fi
                    ;;
            esac
        done
        if [ -z "$found" ]; then
            echo "Error: the keg $keg of $(basename "$lib") has no licence file"
            exit 1
        fi
        echo "    share/licenses/homebrew/$formula:$found"
        LICENSE_WANT+=("share/licenses/homebrew/$formula")
        NOTICE_KEGS+=("$formula:$keg")
        for entry in $KEG_PINNED_LICENSES; do
            [ "${entry%%:*}" = "$formula" ] || continue
            pinned=${entry##*:}
            stage_licenses "$REPO_DIR/licenses" "$dest" "$pinned=$pinned"
            LICENSE_WANT+=("share/licenses/homebrew/$formula/$pinned")
            echo "    share/licenses/homebrew/$formula: $pinned (licenses/)"
            entry=${entry#*:}
            upstream=$version
            if [[ "$version" =~ ^(.+)_[0-9]+$ ]]; then
                upstream=${BASH_REMATCH[1]}
            fi
            if [ "${entry%%:*}" != "$upstream" ]; then
                echo "  WARNING: licenses/$pinned is from $formula ${entry%%:*}, the keg is $version;"
                echo "  check it against the new version (docs/maintenance.md, upgrade checklist)"
            fi
        done
    done
}

# ── Source notice ───────────────────────────────────────────────────────
# share/licenses/SOURCES.md names, for every component the bundle ships under
# a GNU licence (GPL, LGPL or AGPL, alone or as one choice), the source it was
# built from and how to get it, so that a recipient of the bundle or of
# Mach9.app can get the source the licence entitles them to. Step 4c writes it
# from the data the bundle is assembled from.

SOURCE_NOTICE=share/licenses/SOURCES.md
# The wraps build-gstreamer.sh stages in GSTREAMER_DIST/wraps whose tarballs
# the bundle ships under the LGPL, as <wrap>:<licence texts under
# share/licenses, comma separated>. libffi and pcre2 are MIT and BSD.
NOTICE_WRAPS="glib:gstreamer/glib.txt,gstreamer/glib-LICENSES
proxy-libintl:gstreamer/proxy-libintl.txt"

# notice_git_sources: print each git source the notice names as
# <name>|<repository>|<commit>|<licence texts>: this repository, whose
# scripts control how each component is compiled and linked and which the
# LGPL counts as part of the source (mach9_source in sources.sh); WINE_SRC at
# wine_src_commit, which the preflight matched with the Wine SDK; and each
# LGPL component of GIT_SOURCES, the *_REPO its build script fetched from
# with the commit it wrote into its dist, which the preflight matched with
# the pin or *_REF. A repository URL has colons, hence the bars.
notice_git_sources() {
    local name repo file texts
    echo "Mach9 build scripts|$(mach9_source)|mach9/LICENSE"
    echo "Wine|$WINE_SRC|$(wine_src_commit)|wine/LICENSE,wine/COPYING.LIB"
    while IFS=: read -r name repo _ file texts; do
        [ -n "$texts" ] || continue
        echo "$name|${!repo}|$(source_commit "$file")|$texts"
    done <<< "$GIT_SOURCES"
}

# check_sources_published: with --strict-floor, for a bundle that is
# distributed, exit unless every source notice_git_sources names is public
# (published_repo): the notice would otherwise name a commit nobody can
# fetch. Runs in the preflight, before anything is deleted, and needs the
# network for a source whose repository is a URL.
check_sources_published() {
    local name repo commit rc start=$SECONDS bad=0
    [ "$STRICT_FLOOR" -eq 1 ] || return 0
    while IFS='|' read -r name repo commit _; do
        if [ -z "$commit" ]; then
            echo "  ERROR: $name has no commit"
            bad=1
            continue
        fi
        rc=0
        published_repo "$repo" "$commit" >/dev/null || rc=$?
        if [ "$rc" -ne 0 ]; then
            echo "  ERROR: $name at $commit is not published: $(unpublished_reason "$repo" "$commit" "$rc")"
            bad=1
        fi
    done < <(notice_git_sources)
    if [ "$bad" -ne 0 ]; then
        echo "Error: --strict-floor bundles only from published sources, which the source notice names"
        echo "(push the commits or commit the changes and build again, or run where the"
        echo "repositories can be reached; checked in $((SECONDS - start)) s)"
        exit 1
    fi
    echo "  Sources: every source the notice names is published (checked in $((SECONDS - start)) s)."
}

# wrap_value <wrap file> <key>: print the value of <key> in a meson wrap.
wrap_value() {
    sed -n "s/^$2 *= *//p" "$1" | head -n 1
}

# sbom_value <sbom> <key path>: print a string of the SPDX document <sbom>,
# or nothing.
sbom_value() {
    plutil -extract "$2" raw -o - "$1" 2>/dev/null || true
}

# sbom_download <sbom> <index>: print the download URL and SHA-256 of the
# package at <index> of the SPDX document <sbom> as "<url> <sha256>", or
# nothing when it lacks either.
sbom_download() {
    local url sha
    url=$(sbom_value "$1" "packages.$2.downloadLocation")
    case "$url" in
        http://*|https://*) ;;
        *) return 0 ;;
    esac
    [ "$(sbom_value "$1" "packages.$2.checksums.0.algorithm")" = SHA256 ] || return 0
    sha=$(sbom_value "$1" "packages.$2.checksums.0.checksumValue")
    [ -n "$sha" ] && echo "$url $sha"
    return 0
}

# keg_source <formula> <keg>: set KEG_URL, KEG_SHA256, KEG_VERSION and
# KEG_LICENSE from the package of the formula's source archive in the keg's
# SPDX document (sbom.spdx.json, which Homebrew writes into each keg it
# installs, poured from a bottle or built: SPDXRef-Archive-<id>-src, named
# after the formula), KEG_PATCHES to "<url> <sha256>" of each patch the
# document lists as applied to it (SPDXRef-Patch-<id>-<n>), and KEG_TAP from
# the install receipt. The formula's own revision is not recoverable from a
# keg (an install from Homebrew's API records no tap commit), so the patches
# come from the document. Exits when one is missing, a patch included.
keg_source() {
    local formula="$1" keg="$2" sbom="$2/sbom.spdx.json" i=0 id download
    KEG_URL="" KEG_SHA256="" KEG_VERSION="" KEG_LICENSE="" KEG_PATCHES=()
    while id=$(plutil -extract "packages.$i.SPDXID" raw -o - "$sbom" 2>/dev/null); do
        case "$id" in
            SPDXRef-Archive-*-src)
                if [ "$(sbom_value "$sbom" "packages.$i.name")" = "$formula" ]; then
                    download=$(sbom_download "$sbom" "$i")
                    KEG_URL=${download% *}
                    KEG_SHA256=${download##* }
                    KEG_VERSION=$(sbom_value "$sbom" "packages.$i.versionInfo")
                    KEG_LICENSE=$(sbom_value "$sbom" "packages.$i.licenseConcluded")
                fi
                ;;
            SPDXRef-Patch-*)
                download=$(sbom_download "$sbom" "$i")
                if [ -z "$download" ]; then
                    echo "Error: the keg $keg lists the patch $id in sbom.spdx.json without a URL"
                    echo "and SHA-256, so the source notice cannot name it"
                    exit 1
                fi
                KEG_PATCHES+=("$download")
                ;;
        esac
        i=$((i + 1))
    done
    KEG_TAP=$(plutil -extract source.tap raw -o - "$keg/INSTALL_RECEIPT.json" 2>/dev/null) || KEG_TAP=""
    [ "$KEG_LICENSE" != NOASSERTION ] || KEG_LICENSE=""
    if [ -z "$KEG_URL" ] || [ -z "$KEG_SHA256" ] || [ -z "$KEG_VERSION" ] ||
       [ -z "$KEG_LICENSE" ] || [ -z "$KEG_TAP" ]; then
        echo "Error: the keg $keg does not name its source in sbom.spdx.json (the package"
        echo "SPDXRef-Archive-<id>-src named $formula, with URL, SHA-256, version and licence)"
        echo "and its tap in INSTALL_RECEIPT.json, which the source notice needs (brew reinstall $formula)"
        exit 1
    fi
}

# notice_line <text>: add a line to NOTICE.
notice_line() {
    NOTICE+="$1"$'\n'
}

# notice_texts <texts>: add the licence line of a section for the texts, comma
# separated paths under share/licenses, or exit when Step 4c installed one
# of them not.
notice_texts() {
    local t line=""
    for t in ${1//,/ }; do
        if [ ! -e "$LICENSES_DIR/$t" ]; then
            echo "Error: the source notice names share/licenses/$t, which Step 4c did not install"
            exit 1
        fi
        line="${line:+$line, }\`$t\`"
    done
    notice_line "- Licence texts: $line"
}

# write_source_notice: write SOURCE_NOTICE and add it to LICENSE_WANT. One
# section per source:
#  - This repository's scripts, Wine and the LGPL components of GIT_SOURCES
#    (notice_git_sources): the public repository and the commit. A commit no
#    public repository has (published_repo), from a local commit or a tree
#    with uncommitted changes, is written as not published, and one whose
#    repository cannot be reached as not checked, each with a warning.
#    Under --strict-floor the preflight refused both already, and one found
#    here stops the bundle. vkd3d-proton's section also names the patches
#    build-vkd3d-proton.sh applied (PATCHES in its dist).
#  - glib and proxy-libintl (NOTICE_WRAPS): the tarball, its SHA-256 and the
#    patches the wrap GStreamer was built with names.
#  - Wine Mono, which Step 4c installs from its release's binary tarball:
#    the source tarball of that release and its SHA-256, which redist.env
#    pins (WINE_MONO_SRC_URL, WINE_MONO_SRC_SHA256).
#  - Each Homebrew keg Step 3 copied from (NOTICE_KEGS) whose source the
#    keg's SPDX document puts under a licence that names a GNU GPL, LGPL or
#    AGPL, as the only licence or as one choice: the tarball, its SHA-256,
#    the patches and the formula that built it (keg_source).
# Exits when the data of a section or one of its licence texts is missing.
write_source_notice() {
    local name repo commit texts url hash entry wrap file patches p formula keg rc
    local unpublished=()
    NOTICE=""
    notice_line "# Sources of the components under a GNU licence"
    notice_line ""
    notice_line "These components are under the GNU General, Lesser General or Library"
    notice_line "General Public License, or can be used under one of them. Each section"
    notice_line "names the source the component was built from, where to get it, and its"
    notice_line "licence texts, which are in the directory of this file, the engine's"
    notice_line "share/licenses. The first section names the scripts that built the"
    notice_line "others and control how each is compiled and linked."
    notice_line ""
    notice_line "- A repository and a commit: \`git init src\`,"
    notice_line "  \`git -C src fetch <repository> <commit>\`,"
    notice_line "  \`git -C src checkout FETCH_HEAD\` and"
    notice_line "  \`git -C src submodule update --init --recursive\`. The commit is"
    notice_line "  fetched by its hash, since no branch of the repository may have it any"
    notice_line "  more."
    notice_line "- A tarball and a SHA-256: download the tarball and compare its SHA-256."
    notice_line ""
    notice_line "proxy-libintl is linked statically into glib and GStreamer. Both are LGPL"
    notice_line "themselves and are built from the sources below by those scripts, so a"
    notice_line "recipient can modify proxy-libintl and relink them."
    while IFS='|' read -r name repo commit texts; do
        if [ -z "$commit" ]; then
            echo "Error: the source notice has no commit for $name"
            exit 1
        fi
        rc=0
        url=$(published_repo "$repo" "$commit") || rc=$?
        # The preflight checked the same sources, but asks the repositories
        # again here; under --strict-floor an answer that changed in between,
        # such as a host that cannot be reached now, stops the bundle instead
        # of shipping a notice without the source.
        if [ "$rc" -ne 0 ] && [ "$STRICT_FLOOR" -eq 1 ]; then
            echo "Error: $name at $commit is not published: $(unpublished_reason "$repo" "$commit" "$rc");"
            echo "--strict-floor writes no source notice without it"
            exit 1
        fi
        notice_line ""
        notice_line "## $name"
        notice_line ""
        if [ "$rc" -eq 0 ]; then
            notice_line "- Repository: $url"
            notice_line "- Commit: \`$commit\`"
        else
            case "$commit" in
                *-dirty) notice_line "- Source: not published: commit \`${commit%-dirty}\` with uncommitted changes (a local build)" ;;
                *)
                    if [ "$rc" -eq 2 ]; then
                        notice_line "- Source: not checked: commit \`$commit\` of $(source_url "$repo"), which could not be reached (a local build)"
                    else
                        notice_line "- Source: not published: commit \`$commit\`, which no public repository has (a local build)"
                    fi
                    ;;
            esac
            unpublished+=("$name")
        fi
        if [ "$name" = vkd3d-proton ]; then
            while read -r _ p; do
                notice_line "- Patch: \`$p\` in the Mach9 build scripts above"
            done < "$VKD3D_PROTON_DIST/PATCHES"
        fi
        notice_texts "$texts"
    done < <(notice_git_sources)
    while IFS=: read -r wrap texts; do
        file="$GSTREAMER_DIST/wraps/$wrap.wrap"
        url=$(wrap_value "$file" source_url 2>/dev/null)
        hash=$(wrap_value "$file" source_hash 2>/dev/null)
        if [ -z "$url" ] || [ -z "$hash" ]; then
            echo "Error: $GSTREAMER_DIST has no wraps/$wrap.wrap with its source_url and source_hash"
            echo "(run build-gstreamer.sh)"
            exit 1
        fi
        notice_line ""
        notice_line "## $wrap"
        notice_line ""
        notice_line "- Tarball: $url"
        notice_line "- SHA-256: \`$hash\`"
        if [ -n "$(wrap_value "$file" patch_url)" ]; then
            notice_line "- Build files: $(wrap_value "$file" patch_url) (SHA-256 \`$(wrap_value "$file" patch_hash)\`)"
        fi
        patches=""
        for p in $(wrap_value "$file" diff_files | tr ',' ' '); do
            patches="${patches:+$patches, }\`$p\`"
        done
        if [ -n "$patches" ]; then
            notice_line "- Patches: $patches in \`subprojects/packagefiles/\` of GStreamer's source above"
        fi
        notice_texts "$texts"
    done <<< "$NOTICE_WRAPS"
    notice_line ""
    notice_line "## Wine Mono"
    notice_line ""
    notice_line "- Tarball: $WINE_MONO_SRC_URL"
    notice_line "- SHA-256: \`$WINE_MONO_SRC_SHA256\`"
    notice_line "- Installed unchanged from the same release's ${WINE_MONO_URL##*/}"
    notice_texts "${WINE_MONO_LICENSE#share/licenses/},wine/COPYING.LIB"
    for entry in "${NOTICE_KEGS[@]}"; do
        formula=${entry%%:*}
        keg=${entry#*:}
        keg_source "$formula" "$keg"
        case "$KEG_LICENSE" in
            *GPL*) ;;
            *) continue ;;
        esac
        notice_line ""
        notice_line "## $formula (Homebrew)"
        notice_line ""
        notice_line "- Tarball: $KEG_URL"
        notice_line "- SHA-256: \`$KEG_SHA256\`"
        for p in "${KEG_PATCHES[@]}"; do
            notice_line "- Patch: ${p% *} (SHA-256 \`${p##* }\`)"
        done
        notice_line "- Built by: the formula $formula of the Homebrew tap $KEG_TAP, version"
        notice_line "  $KEG_VERSION (keg ${keg##*/})"
        notice_line "- Licence, as Homebrew gives it: $KEG_LICENSE"
        notice_texts "homebrew/$formula"
    done
    printf '%s' "$NOTICE" > "$WINE_DIR/$SOURCE_NOTICE"
    LICENSE_WANT+=("$SOURCE_NOTICE")
    echo "    $SOURCE_NOTICE: $(grep -c '^## ' "$WINE_DIR/$SOURCE_NOTICE") components"
    if [ ${#unpublished[@]} -gt 0 ]; then
        p=$(printf '%s, ' "${unpublished[@]}")
        echo "  WARNING: $SOURCE_NOTICE names no public source for ${p%, };"
        echo "  this bundle is for local use only (--strict-floor refuses it)"
    fi
}

# check_rpath_deps <dylib>...: report every @rpath dependency of the dylibs
# in lib/external that does not resolve inside the bundle through one of the
# dylib's own LC_RPATH entries, and set LEAKED=1. Step 3 rewrites each one
# it copies to @loader_path, so any left over would be resolved by dyld
# against whatever the host has, or not at all.
check_rpath_deps() {
    local f dep name rp dir found
    for f in "$@"; do
        [ -e "$f" ] || continue
        for dep in $(otool -L "$f" | tail -n +3 | awk '{print $1}'); do
            case "$dep" in
                @rpath/*) ;;
                *) continue ;;
            esac
            name="${dep#@rpath/}"
            found=0
            while IFS= read -r rp; do
                case "$rp" in
                    @loader_path|@loader_path/*)
                        dir="$(dirname "$f")${rp#@loader_path}"
                        if dir_in_bundle "$dir" && [ -f "$dir/$name" ]; then
                            found=1
                            break
                        fi
                        ;;
                esac
            done < <(rpath_entries "$f")
            if [ "$found" -eq 0 ]; then
                echo "  ERROR: $(basename "$f") loads $dep, which no LC_RPATH entry of it resolves inside the bundle"
                LEAKED=1
            fi
        done
    done
}

# check_dylibs_load <dylib>...: dlopen each dylib, in a process of its own
# with no DYLD_* variable set, so that dyld resolves its dependencies from
# the bundle as Wine's modules do, and exit naming every one that does not
# load. A missing dependency otherwise only shows when Wine tries the
# library at run time, and Wine falls back without it (no FreeType, for
# one). The program comes from smoke/dlopen.c.
check_dylibs_load() {
    local f bad=0
    xcrun clang -O2 -o "$TMP_DIR/dlopen" "$REPO_DIR/smoke/dlopen.c"
    for f in "$@"; do
        if ! env -u DYLD_LIBRARY_PATH -u DYLD_FALLBACK_LIBRARY_PATH \
                -u DYLD_FRAMEWORK_PATH -u DYLD_FALLBACK_FRAMEWORK_PATH \
                -u DYLD_INSERT_LIBRARIES "$TMP_DIR/dlopen" "$f"; then
            bad=1
        fi
    done
    if [ "$bad" -ne 0 ]; then
        echo "Error: bundled libraries do not load; the bundle is not self-contained"
        exit 1
    fi
}

# check_minos <path>...: report every Mach-O under the paths whose minos is
# newer than MACOS_FLOOR, then exit with --strict-floor or warn without it.
# This looks at executables, .dylib and .so files, and skips files with no
# LC_BUILD_VERSION (not Mach-O, or too old to have one). For a universal file
# the newest slice counts. If no file had a minos at all, nothing was
# checked, which is an error with or without --strict-floor.
check_minos() {
    local f rel minos bad=0 checked=0
    if ! command -v otool >/dev/null; then
        echo "Error: otool not found (it comes with the Xcode command line tools)"
        exit 1
    fi
    while IFS= read -r f; do
        rel=${f#"$WINE_DIR"/}
        minos=$(macho_minos "$f")
        [ -n "$minos" ] || continue
        checked=$((checked + 1))
        if macos_newer "$minos" "$MACOS_FLOOR"; then
            echo "  too new: minos $minos, floor $MACOS_FLOOR  $rel"
            bad=1
        fi
    done < <(find "$@" -type f \( -perm +111 -o -name '*.dylib' -o -name '*.so' \))
    if [ "$checked" -eq 0 ]; then
        echo "Error: no Mach-O with an LC_BUILD_VERSION found under $*"
        echo "(otool -l printed no minos for any file, so nothing was checked)"
        exit 1
    fi
    if [ "$bad" -eq 0 ]; then
        echo "  $checked Mach-O files meet the floor (macOS $MACOS_FLOOR)."
        return 0
    fi
    if [ "$STRICT_FLOOR" -eq 1 ]; then
        echo "Error: the above need a newer macOS than the floor"
        exit 1
    fi
    echo "  WARNING: the above need a newer macOS than the floor and will not"
    echo "  load on older systems (--strict-floor makes this an error)"
}

# check_floor_newer_imports: exit if a unix module, the loader, a dylib it
# links from wine.app or wineserver imports a function of FLOOR_NEWER_FUNCS
# (profile.sh) while the floor is below that function's version. profile.sh
# keeps such functions from configure, but a build tree configured before
# that, or one whose configure ran without the override, still calls them,
# weak-imported, and minos does not show it. The unix modules of the
# default dir (DXMT's winemetal.so among them, which the dxmt tree links to)
# and of the Direct3D trees (Mullion's mullionmetal.so) are checked. A
# path that resolves to a file already checked (the loader's symlinks) is
# skipped. A module that checks availability before it calls the function
# would be flagged as well, although it is safe; none in the bundle does
# that today.
check_floor_newer_imports() {
    local func name f real rel syms seen checked=0 bad=0 files=()
    if ! command -v nm >/dev/null; then
        echo "Error: nm not found (it comes with the Xcode command line tools)"
        exit 1
    fi
    files=("$WINE_DIR/bin/wine" "$WINE_DIR/bin/wineserver" "$unixdir/wine"
           "$APP_DIR/Contents/MacOS/wine" "$APP_DIR"/Contents/Frameworks/*.dylib
           "$unixdir"/*.so "$WINE_DIR"/lib/wine/{dxgi,d3d12}/*/"$UNIX_DIR"/*.so
           "$WINE_DIR"/lib/wine/d3d9/*/"$UNIX_DIR"/*.so)
    for func in $FLOOR_NEWER_FUNCS; do
        macos_newer "${func#*:}" "$MACOS_FLOOR" || continue
        checked=$((checked + 1))
        name=${func%%:*}
        seen=$'\n'
        for f in "${files[@]}"; do
            [ -e "$f" ] || continue
            real=$(perl -MCwd=abs_path -e 'print abs_path(shift)' "$f")
            case "$seen" in *$'\n'"$real"$'\n'*) continue ;; esac
            seen+="$real"$'\n'
            rel=${f#"$WINE_DIR"/}
            syms=$(nm -u "$f" 2>"$TMP_DIR/nm.err") || {
                echo "Error: nm cannot read $rel:"
                cat "$TMP_DIR/nm.err"
                exit 1
            }
            if grep -qx "_$name" <<< "$syms"; then
                echo "  ERROR: $rel imports $name, a function newer than the floor"
                echo "    (macOS has it from ${func#*:} on, the floor is $MACOS_FLOOR)."
                echo "    $(floor_import_hint "$rel")"
                bad=1
            fi
        done
    done
    if [ "$checked" -eq 0 ]; then
        echo "  No function of FLOOR_NEWER_FUNCS is newer than the floor $MACOS_FLOOR; nothing to check."
        return 0
    fi
    if [ "$bad" -ne 0 ]; then
        echo "Error: the modules above import functions newer than the floor"
        exit 1
    fi
    echo "  No module imports a function of FLOOR_NEWER_FUNCS newer than the floor."
}

# check_host_symbols: exit if a host library of the bundle exports a symbol of
# LLVM or a C++ one, or if two have an Objective-C class of the same name. One
# process can load several of them: DXMT's winemetal.so and Mullion's
# mullionmetal.so link different versions of LLVM. dyld gives every library the
# first definition of a weak symbol that any of them exports, and the
# Objective-C runtime keeps one class of a name, so a library would run
# another's code.
check_host_symbols() {
    local f rel count classes="$TMP_DIR/objc-classes" bad=0 libs=0
    : >"$classes"
    while IFS= read -r f; do
        rel=${f#"$WINE_DIR"/}
        libs=$((libs + 1))
        nm -gU "$f" >"$TMP_DIR/exports" 2>"$TMP_DIR/nm.err" || {
            echo "Error: nm cannot read $rel:"
            cat "$TMP_DIR/nm.err"
            exit 1
        }
        count=$(grep -cE ' (__Z|_LLVM)' "$TMP_DIR/exports" || true)
        if [ "$count" -ne 0 ]; then
            echo "  ERROR: $rel exports $count C++ or LLVM symbols, such as"
            grep -E -m 3 ' (__Z|_LLVM)' "$TMP_DIR/exports" | sed 's/^.* /    /'
            bad=1
        fi
        dyld_info -objc "$f" >"$TMP_DIR/objc" 2>"$TMP_DIR/nm.err" || {
            echo "Error: dyld_info cannot read $rel:"
            cat "$TMP_DIR/nm.err"
            exit 1
        }
        sed -n 's/^ *@interface \([A-Za-z0-9_$]*\) :.*/\1/p' "$TMP_DIR/objc" | sed "s|\$| $rel|" >>"$classes"
    done < <(find "$APP_DIR" \( -name '*.so' -o -name '*.dylib' \) -type f)
    # winemac.so always has classes: without them the listing was not read
    if ! grep -q '^WineApplication ' "$classes"; then
        echo "Error: dyld_info lists no class WineApplication of winemac.so"
        exit 1
    fi
    if [ -n "$(cut -d' ' -f1 "$classes" | sort | uniq -d)" ]; then
        echo "  ERROR: these Objective-C classes are in more than one library:"
        sort "$classes" | awk '$1 == name { print "    " line; print "    " $0 } { name = $1; line = $0 }' | uniq
        bad=1
    fi
    if [ "$bad" -ne 0 ]; then
        echo "Error: the libraries above would run each other's code in one process"
        exit 1
    fi
    echo "  None of the $libs host libraries exports C++ or LLVM symbols or shares an Objective-C class name."
}

# floor_import_hint <rel>: what to do about the module <rel> (a path in the
# bundle) importing a function newer than the floor, by where it comes from.
floor_import_hint() {
    case "$1" in
        lib/wine/d3d9/*)
            echo "It comes from the mtld3d release pinned in redist.env, which needs the fix." ;;
        */compatdb.so)
            echo "It is compatdb.so, which this script builds from compatdb/; fix the crate." ;;
        lib/wine/d3d12/mullion/*)
            echo "It is Mullion's, built by build-mullion.sh; fix Mullion or how it is built." ;;
        */winemetal.so)
            echo "It is DXMT's, built by build-dxmt.sh; fix DXMT or how it is built." ;;
        */libwow64fex.so|*/libarm64ecfex.so)
            echo "It is FEX's, built by build-fex.sh; fix FEX or how it is built." ;;
        *)
            echo "It comes from the Wine build, which configure set up without the"
            echo "    FLOOR_NEWER_FUNCS overrides: run build-wine.sh with --clean." ;;
    esac
}

# run_limited <seconds> <log> <command>...: run the command with its output in
# <log>, and stop it with SIGALRM after <seconds>. Sets RUN_STATUS to its exit
# status; 142 (128 + SIGALRM) means the limit was reached. perl, because macOS
# has no timeout(1).
# At the limit, before anything is stopped, perl prints the pid and command
# line of the command and of every process of the prefix that a WINEPREFIX=
# argument of the command names, and a sample of each, taken side by side:
# the processes stop with the prefix's wineserver (smoke_stop), and the
# prefix goes with TMP_DIR. The prefix's processes are its wineserver, the
# one that works from the prefix's server directory (server-<dev>-<ino> in
# hex), and each process with a unix socket connected to that wineserver, so
# the processes of other prefixes are left alone. Their environment cannot
# tell: Wine writes the Windows command line over the strings that ps -E
# reads. sample gets -file: without it, sample also keeps a copy of each
# report in /tmp. ps and lsof run as children with a deadline of 10 seconds
# for the whole listing and the samples with one of 60, and each that runs
# past its deadline is killed: lsof can block in stat on an unresponsive
# mount, and the root must still get its SIGALRM, at most about 75 seconds
# after the limit. The command is perl's child and only perl reaps it, and
# the alarm handler goes on only while waitpid says it is not reaped, so the
# pid it signals cannot have passed to another process; the same holds for
# each helper it kills.
run_limited() {
    local secs="$1" log="$2"
    shift 2
    RUN_STATUS=0
    perl -e '
        my ($secs, $log) = splice(@ARGV, 0, 2);
        my ($prefix, $pid, $status, $late);
        /^WINEPREFIX=(.+)/s and $prefix = $1 for @ARGV;
        $pid = fork() // die "fork: $!\n";
        if (!$pid) {
            open(STDOUT, ">", $log) or die "$log: $!\n";
            open(STDERR, ">&STDOUT") or die "$log: $!\n";
            exec @ARGV or die "exec: $!\n";
        }
        $| = 1;
        $SIG{ALRM} = sub {
            local ($?, $!);
            require POSIX;
            my $r = waitpid($pid, POSIX::WNOHANG());
            $status = $? if $r == $pid;
            return if $r != 0;
            $late = 1;
            my @pids = ($pid);
            my (@servers, $server, $p, $cut, %sock, %peer, %client, %cmd, %sampler);
            my $d = "";
            my @st = defined $prefix ? stat $prefix : ();
            my $dir = @st ? sprintf("server-%x-%x", @st[0, 1]) : undef;
            # Wait for the child $c until $end; past it, kill it and wait two
            # seconds more for it. True when it ended by itself.
            my $reap = sub {
                my ($c, $end) = @_;
                my $w;
                select(undef, undef, undef, 0.05)
                    while ($w = waitpid($c, POSIX::WNOHANG())) == 0 && time < $end;
                return 1 if $w != 0;
                kill("KILL", $c);
                select(undef, undef, undef, 0.05)
                    while waitpid($c, POSIX::WNOHANG()) == 0 && time < $end + 2;
                return 0;
            };
            my $until = time + 10;
            # The output lines of a command of the listing, nothing once one
            # of them has run past the deadline of the listing.
            my $lines = sub {
                return () if $cut;
                my $c = fork() // return ();
                if (!$c) {
                    open(STDOUT, ">", "$log.list") or POSIX::_exit(1);
                    exec(@_) or POSIX::_exit(1);
                }
                if (!$reap->($c, $until)) {
                    $cut = 1;
                    return ();
                }
                open(my $h, "<", "$log.list") or return ();
                return <$h>;
            };
            for (defined $dir ? $lines->(qw(ps -A -o pid= -o comm=)) : ()) {
                push @servers, $1 if m{^\s*(\d+) (?:.*/)?wineserver\s*$};
            }
            for (@servers ? $lines->(qw(lsof -w -a -d cwd -Fn -p), join(",", @servers)) : ()) {
                $p = $1 if /^p(\d+)$/;
                $server //= $p if m{^n.*/\Q$dir\E$};
            }
            for (defined $server ? $lines->(qw(lsof -w -a -U -Fdn -p), $server) : ()) {
                $sock{$1} = 1 if /^d(0x[0-9a-f]+)$/;
                $peer{$1} = 1 if /^n->(0x[0-9a-f]+)$/;
            }
            for (%sock ? $lines->(qw(lsof -w -U -Fpdn)) : ()) {
                if (/^p(\d+)$/) {
                    $p = $1;
                } elsif (/^f/) {
                    $d = "";
                } elsif (/^d(0x[0-9a-f]+)$/) {
                    $d = $1;
                } elsif (/^n->(0x[0-9a-f]+)$/ && ($sock{$1} || $peer{$d})) {
                    $client{$p} = 1;
                }
            }
            delete $client{$pid};
            if (defined $server) {
                delete $client{$server};
                push @pids, sort({ $a <=> $b } keys %client), $server;
            }
            for ($lines->(qw(ps -ww -o pid= -o command= -p), join(",", @pids))) {
                chomp;
                $cmd{$1} = $2 if /^\s*(\d+) (.*)/s;
            }
            print "  Reached the limit of $secs seconds with these processes:\n";
            print "  (Listing them took more than 10 seconds and was cut short.)\n" if $cut;
            print "    $_ ", $cmd{$_} // ($cut ? "" : "(gone)"), "\n" for @pids;
            for $p (@pids) {
                my $s = fork() // next;
                if (!$s) {
                    open(STDOUT, ">", "$log.sample-$p.log") or POSIX::_exit(1);
                    open(STDERR, ">&STDOUT") or POSIX::_exit(1);
                    exec("/usr/bin/sample", $p, 2, "-mayDie", "-file", "$log.sample-$p")
                        or POSIX::_exit(1);
                }
                $sampler{$p} = $s;
            }
            my $deadline = time + 60;
            for $p (@pids) {
                my $s = $sampler{$p} // next;
                $reap->($s, $deadline);
                print "  Sample of $p ", $cmd{$p} // ($cut ? "" : "(gone)"), ":\n";
                my $f = -s "$log.sample-$p" ? "$log.sample-$p" : "$log.sample-$p.log";
                if (open(my $h, "<", $f)) {
                    print while <$h>;
                    close $h;
                }
            }
            kill("ALRM", $pid);
        };
        alarm $secs;
        $status = $? if waitpid($pid, 0) == $pid;
        alarm 0;
        exit 142 if $late;
        exit(($status & 127) ? 128 + ($status & 127) : $status >> 8);
    ' "$secs" "$log" "$@" || RUN_STATUS=$?
}

# check_rules_read <label> <log>: exit unless compatdb.so read every rule of
# the run <label> logged in <log> without a warning.
# It ignores a field it cannot read and applies the rest of the record, but
# drops the whole record when that field is a matcher, so a smoke rule with a
# key or value it does not know would otherwise still run, or not apply.
check_rules_read() {
    if grep -q "compatdb: .*warning:" "$2"; then
        echo "Error: compatdb.so could not read every rule of $1"
        grep "compatdb: .*warning:" "$2"
        smoke_stop
        exit 1
    fi
}

# check_default_trees <arch> <log>: exit unless compatdb.so reported in <log>
# the tree the built-in rules for dxgi, d3d9 and d3d8 give a process of
# <arch> (an arch of SMOKE_PE_ARCHS), the first of DXGI_VALUES and of the
# other two families' lists in profile.sh. The dxgi and d3d9 trees are the same for every arch; only an
# i686 process gets a d3d8 tree, and a 64-bit one logs that it gets none.
# The "(from ...)" lines only appear once it found and prepended them.
check_default_trees() {
    local arch="$1" log="$2" want wants
    wants=("dxgi = $DXGI_DEFAULT (from" "d3d9 = ${D3D9_IMPLS%% *} (from")
    if [ "$arch" = i686 ]; then
        wants+=("d3d8 = ${D3D8_IMPLS%% *} (from")
    else
        wants+=("d3d8 = mtld3d, built-in: no tree")
    fi
    for want in "${wants[@]}"; do
        if ! grep -q "compatdb: .*$want" "$log"; then
            echo "Error: compatdb.so did not report '$want' for $arch"
            grep "compatdb:" "$log" || echo "  (no compatdb lines at all)"
            exit 1
        fi
    done
    echo "  compatdb.so loads and finds its trees."
}

# smoke_test: run the bundled wine through the signed loader and check that
# native, x86_64 and i386 programs run, the last two under FEX.
# Every run has a time limit, since an emulator problem tends to show as a
# hang rather than an error. The caller's WINE_COMPATDB, WINE_COMPATDB_FILE,
# WINE_COMPATDB_APP_PID, WINE_D3D_CONFIG, WINEDLLOVERRIDES and WINENCPU and
# every WINEMSYNC*, FEX_*, VK_*, VKD3D_*, DXMT_*, MULLION_*, MESA_*, MTL_*,
# METAL_* and GST_* variable are dropped so that the built-in rules and the
# defaults of Wine, FEX, the Vulkan loader, vkd3d-proton, DXMT, Mullion,
# KosmicKrisp, Metal and GStreamer decide; only vkd3d-proton's pipeline cache
# is moved into the prefix, check_fex_runs sets FEX_SMCCHECKS=full on one run
# per arch, FEX_DISKCACHE=1 on two others, both on a third, WINENCPU=2 on a
# fourth and FEX_DISABLEL2CACHE=0 on a fifth, check_streamout_runs and
# check_dxmt_runs turn off the shader cache of DXMT or Mullion for their runs
# and turn on Metal shader validation, check_dxmt_runs for a second run of each
# case, check_storeorder_runs turns off DXMT's shader cache,
# check_child_env_runs exports FEX_X87REDUCEDPRECISION=0 on one run per arch,
# and check_linger_runs sets WINE_COMPATDB_APP_PID on one run.
# check_modeset_runs and one leg of check_registrymode_runs set a
# WINE_COMPATDB rule that turns emulate_modeset off for every process.
# The checks that need a Vulkan device change on a Mac without a Metal 4 GPU
# (metal4_probe), and the ones that need an OpenGL context on a Mac without
# an accelerated OpenGL renderer (gl_probe). Each probe decides only its own
# checks.
smoke_test() {
    local version log arch cc exe marker markers var dlls impl
    local wine_env=(env -u WINE_COMPATDB -u WINE_COMPATDB_FILE -u WINE_COMPATDB_APP_PID
                    -u WINE_D3D_CONFIG -u WINEDLLOVERRIDES -u WINENCPU)
    for var in $(compgen -e | grep -E '^(WINEMSYNC|FEX_|VK_|VKD3D_|DXMT_|MULLION_|MESA_|MTL_|METAL_|GST_)'); do
        wine_env+=(-u "$var")
    done
    wine_env+=(WINEPREFIX="$TMP_DIR/prefix" WINEDEBUG=-all)
    # vkd3d-proton writes its pipeline cache into the working directory
    # unless told otherwise, which would leave a vkd3d-proton.cache in the
    # caller's directory (or BUILD_DIR, where a full bundle runs this). The
    # prefix goes away with TMP_DIR. vkd3d-proton maps a unix path to Z:.
    wine_env+=(VKD3D_SHADER_CACHE_PATH="$TMP_DIR/prefix")
    # Mesa's disk cache of translated shaders is one per user. The checks
    # must not fill the one the user's games have, nor pass on what an
    # earlier bundle step left in it.
    wine_env+=(MESA_SHADER_CACHE_DIR="$TMP_DIR/mesa-cache")
    # Past its limit, Mullion empties the Metal caches of the programs the
    # user started longest ago. The checks must not.
    wine_env+=(MULLION_METAL_CACHE_LIMIT=0)
    # The host programs on the bundle's Vulkan or EGL. They run without the
    # cache: some read the MSL text KosmicKrisp logs when it translates a
    # shader, which a cache hit does not do.
    HOST_ENV=(env -i PATH=/usr/bin:/bin VK_DRIVER_FILES="$WINE_DIR/share/vulkan/icd.d"
              MESA_SHADER_CACHE_DISABLE=true)
    version=$("$WINE_DIR/bin/wine" --version) || {
        echo "Error: bundled wine failed to run"
        exit 1
    }
    echo "  Testing: $version"
    check_realloc_probe
    metal4_probe
    if [ "$METAL4" -eq 1 ]; then
        echo "  Metal 4 GPU for KosmicKrisp: $METAL_DEVICES"
    else
        echo "  No Metal 4 GPU ($METAL_DEVICES): skipping the checks that need a"
        echo "  KosmicKrisp device. vulkan.exe and d3d12.exe have to find the driver and no"
        echo "  GPU instead, and the d3ddevice.exe runs on DXMT and on wined3d's Vulkan"
        echo "  renderer are skipped."
    fi
    gl_probe
    # The Mac driver's OpenGL runs on Zink, with compatdb's opengl=egl, when
    # a GPU supports the Metal 4 family: the bundle always has Mesa's EGL
    # (Step 5 checks it).
    ZINK_GL=$METAL4
    # compatdb's built-in opengl rule asks winemac.drv for Mesa's EGL,
    # which gives no OpenGL without Zink. There, the runs of wgl.exe and
    # d3ddevice.exe on it must get none (check_wgl_runs, check_d3d_devices),
    # and wined3dcs.exe, which needs OpenGL, gets a WINE_COMPATDB rule with
    # opengl=cgl, which wins over the built-in rule for that program, and
    # Apple's renderer (GL_SETTING, which check_wined3d_cs_runs adds to its
    # program's rule).
    GL_SETTING=""
    if [ "$ZINK_GL" -eq 1 ]; then
        echo "  OpenGL runs on Zink, through compatdb's opengl=egl."
    else
        GL_SETTING=";opengl=cgl"
        echo "  No Zink: with compatdb's opengl=egl wgl.exe and d3ddevice.exe on wined3d must"
        echo "  get no OpenGL, and wined3dcs.exe gets a rule with opengl=cgl for Apple's."
    fi
    if [ "$ACCEL_GL" -eq 1 ]; then
        echo "  Accelerated Apple OpenGL renderer for winemac.drv: $GL_RENDERERS"
    else
        echo "  No accelerated Apple OpenGL renderer ($GL_RENDERERS): wgl.exe does not run"
        echo "  with opengl=cgl, and d3ddevice.exe on wined3d with opengl=cgl must find no"
        echo "  renderer."
    fi
    # Outside Wine, so before the prefix boots.
    check_egl_host
    check_vkalias_host
    check_vkinvariance_host
    check_vkclipcache_host
    check_vkwaveloop_host
    check_vkmiplod_host
    check_vkdepthbias_host
    check_vkmemtypes_host
    check_vkr64view_host
    check_vkaspectcopy_host
    check_vkmsaspectcopy_host
    check_vkmsstore_host
    check_vkendbarrier_host
    check_vksparsebc_host
    check_vkpassorder_host
    check_vkpassscissors_host
    check_vkunusedatt_host
    check_vkatomic64_host
    check_vkatomic64lanes_host
    check_vkatomic64umax_host
    check_vkcoherent_host
    check_vktexelorder_host
    check_vksamplewrites_host
    check_vkearlywrites_host
    check_vktimestamp_host
    check_vksplit_host
    check_vkstatsfs_host
    check_vkmsltext_host
    check_vkminmax_host
    check_vkhidden_host
    check_vkhang_host
    check_vkbind_host
    check_vkscratch_host
    check_vksparse_host
    check_vksparsealias_host
    check_vksparseunmap_host
    check_vkupdate_host
    check_vkoffset_host
    check_vknest_host
    check_vkdeadelse_host
    check_vkretry_host
    check_vkpostpone_host
    check_vkstoreorder_host
    check_disk_cache_host
    check_vkbitcount_host
    check_gst_host

    # wineboot creates the prefix here, so the limit is generous. Only the
    # built-in rules and the bundle keep the Mono and Gecko installers from
    # opening a dialog, as in a prefix the launcher creates: mshtml is
    # disabled in every process, and mscoree, which rundll32.exe registers
    # with wine.inf's DLLs, finds the bundle's Wine Mono and installs it
    # into the prefix instead (check_clrhost_runs runs on it). A boot that
    # hangs until the limit can be such a dialog.
    # The wineserver starts first and finds an empty prefix, as when a script
    # keeps a persistent one: ntdll makes drive_c just before the first program
    # connects, and the server has to make C:\windows\system32 after that and
    # before wineboot starts services.exe. The server's output goes to a log
    # of its own, and the server ends 30 seconds after its last process, for
    # the reasons in check_desktopmode_runs.
    time_mark "smoke: prefix boot"
    echo "  Booting a throwaway prefix whose wineserver runs already..."
    mkdir "$TMP_DIR/prefix"
    log="$TMP_DIR/boot-server.log"
    if ! "${wine_env[@]}" "$WINE_DIR/bin/wineserver" -p30 >"$log" 2>&1 </dev/null; then
        echo "Error: the wineserver of the prefix boot did not start"
        cat "$log"
        exit 1
    fi
    log="$TMP_DIR/smoke.log"
    run_limited 600 "$log" "${wine_env[@]}" "$WINE_DIR/bin/wine" cmd /c exit
    smoke_check "the prefix boot (cmd /c exit)" 600 "$log"
    # compatdb.so logs a block in every process; `wine --version` never loads
    # ntdll, so these lines are the first proof that the library loads.
    if ! grep -q "compatdb:" "$log"; then
        echo "Error: compatdb.so wrote no log lines while the prefix booted"
        cat "$log"
        smoke_stop
        exit 1
    fi
    check_new_prefix "$TMP_DIR/prefix" "$TMP_DIR/prefix/drive_c" "$log" "${wine_env[@]}"
    # msync is on by default, and the caller's WINEMSYNC* variables are
    # dropped above. The wineserver started above writes "msync: up and
    # running." to stderr, whatever WINEDEBUG says, only once its launchd
    # service is registered and msync is on; when registration fails it
    # prints an "msync: error:" line and runs without msync. Its other
    # "msync: error:" lines are failures too, while the "msync: error
    # setting ..." lines (no colon) only report a thread scheduling policy
    # it could not set and are not. A wineserver without msync was built
    # from a Wine source that lacks it, which is an error.
    log="$TMP_DIR/boot-server.log"
    if ! grep -qF "msync: up and running." "$log" || grep -q "^msync: error:" "$log" "$TMP_DIR/smoke.log"; then
        echo "Error: the wineserver of the prefix boot did not start msync:"
        grep -h "msync" "$log" "$TMP_DIR/smoke.log" || echo "  (no msync lines at all)"
        smoke_stop
        exit 1
    else
        echo "  The wineserver runs msync."
    fi
    check_c_drive_elsewhere "${wine_env[@]}"
    check_service_repair "${wine_env[@]}"
    check_wineboot_services "${wine_env[@]}"

    # A program that crashes would otherwise wait in winedbg's crash dialog
    # until the time limit, and look like a hang. Without the dialog winedbg
    # writes the backtrace to the log and the program exits at once.
    log="$TMP_DIR/crash-dialog.log"
    run_limited 120 "$log" "${wine_env[@]}" "$WINE_DIR/bin/wine" reg add \
        'HKCU\Software\Wine\WineDbg' /v ShowCrashDialog /t REG_DWORD /d 0 /f
    smoke_check "turning winedbg's crash dialog off (reg add)" 120 "$log"

    time_mark "smoke: i386 cmd.exe under FEX"
    echo "  Starting the i386 cmd.exe under FEX..."
    log="$TMP_DIR/wow64.log"
    run_limited 120 "$log" "${wine_env[@]}" "$WINE_DIR/bin/wine" 'C:\windows\syswow64\cmd.exe' /c exit
    smoke_check "the i386 cmd.exe" 120 "$log"

    # One console program per PE architecture in SMOKE_PE_ARCHS, built here so
    # the test does not depend on what the prefix happens to contain. Each
    # prints a marker naming the architecture it was compiled for, then loads
    # the DLLs it is given and says whether all of them loaded. Its compatdb
    # lines say which trees it got: the ones the built-in dxgi and d3d9
    # rules give every arch and the d3d8 tree the built-in d3d8 rule gives
    # i686 alone (compatdb/core/src/builtin.rs). An x86
    # program loads dxgi.dll and d3d9.dll. A native ARM64 program also loads
    # winemetal.dll and mtld3d.dll, which only the dxmt and mtld3d
    # trees have, so the loads show that the ARM64 halves of DXMT's and mtld3d's
    # ARM64X DLLs came in through the hybrid placeholders of their names
    # (Step 4, the markers), whose machines Step 5 has checked.
    for arch in $SMOKE_PE_ARCHS; do
        cc="$MINGW_DIR/bin/$arch-w64-mingw32-clang"
        exe="$TMP_DIR/hello-$arch.exe"
        "$cc" -O2 -o "$exe" "$REPO_DIR/smoke/hello.c"
        if [ "$arch" != aarch64 ]; then
            dlls=(dxgi.dll d3d9.dll)
        else
            dlls=(dxgi.dll winemetal.dll d3d9.dll mtld3d.dll)
        fi
        time_mark "smoke: hello.exe $arch"
        echo "  Running hello.exe for $arch..."
        log="$TMP_DIR/hello-$arch.log"
        run_limited 120 "$log" "${wine_env[@]}" "$WINE_DIR/bin/wine" "$exe" "${dlls[@]}"
        smoke_check "hello.exe for $arch" 120 "$log"
        markers=("wine-build smoke test: hello from $arch"
                 "wine-build smoke test: $arch loads ${dlls[*]}")
        for marker in "${markers[@]}"; do
            if ! grep -q "$marker" "$log"; then
                echo "Error: hello.exe for $arch did not print '$marker'"
                cat "$log"
                smoke_stop
                exit 1
            fi
        done
        grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
        check_default_trees "$arch" "$log"
    done
    check_exec_path_runs "${wine_env[@]}"
    echo "  Loading each Direct3D tree's modules..."
    check_tree_loads x86_64 "${wine_env[@]}"
    check_tree_loads i686 "${wine_env[@]}"
    check_tree_loads aarch64 "${wine_env[@]}"
    check_default_resets "${wine_env[@]}"
    check_rules_file "${wine_env[@]}"
    check_child_env_runs "${wine_env[@]}"
    check_wgl_runs "${wine_env[@]}"
    check_glclientptr_runs "${wine_env[@]}"
    check_vulkan_runs "${wine_env[@]}"
    for impl in $(d3d12_values); do
        echo "  Direct3D 12 with dxgi=$impl..."
        check_d3d12_runs "$impl" "${wine_env[@]}"
        check_d3dboth_runs "$impl" "${wine_env[@]}"
        check_nvext_runs "$impl" "${wine_env[@]}"
    done
    check_streamout_runs "${wine_env[@]}"
    check_dxmt_runs "${wine_env[@]}"
    check_nvdriver_runs "${wine_env[@]}"
    check_otherwindow_runs "${wine_env[@]}"
    check_clientview_runs "${wine_env[@]}"
    check_sharedres_runs "${wine_env[@]}"
    echo "  The order of a thread's texture stores on DXMT..."
    check_storeorder_runs "${wine_env[@]}"
    check_d3d_devices "${wine_env[@]}"
    check_wined3d_cs_runs "${wine_env[@]}"
    check_wmadec_runs "${wine_env[@]}"
    check_fex_runs "${wine_env[@]}"
    check_exceptflags_runs "${wine_env[@]}"
    check_emureturn_runs "${wine_env[@]}"
    check_attach_runs "${wine_env[@]}"
    check_terminate_runs "${wine_env[@]}"
    check_ntdll_runs "${wine_env[@]}"
    check_overlapped_runs "${wine_env[@]}"
    check_tls_runs "${wine_env[@]}"
    check_vcruntime_runs "${wine_env[@]}"
    check_clrhost_runs "${wine_env[@]}"
    check_native_dotnet_kept "${wine_env[@]}"
    check_regdlls_runs "${wine_env[@]}"
    check_netshim_runs "${wine_env[@]}"
    check_d3dkmtprio_runs "${wine_env[@]}"
    check_d3dversion_runs "${wine_env[@]}"
    check_reloc_runs "${wine_env[@]}"
    check_menurect_runs "${wine_env[@]}"
    check_imeopen_runs "${wine_env[@]}"
    check_unixcall_runs "${wine_env[@]}"
    check_unixfault_runs "${wine_env[@]}"
    check_unixload_runs "${wine_env[@]}"
    check_steamclient_runs "${wine_env[@]}"
    check_ecimport_runs "${wine_env[@]}"
    check_linger_runs "${wine_env[@]}"
    check_desktopmode_runs "${wine_env[@]}"
    check_modeset_runs "${wine_env[@]}"
    check_registrymode_runs "${wine_env[@]}"
    check_sourcelink_runs "${wine_env[@]}"
    check_modeclip_runs "${wine_env[@]}"
    check_ownedcover_run "${wine_env[@]}"
    check_colorkey_run "${wine_env[@]}"
    check_layers_runs "${wine_env[@]}"
    check_sizing_run "${wine_env[@]}"
    check_rawmotion_run "${wine_env[@]}"
    check_capturekeys_runs "${wine_env[@]}"
    check_serverkill_runs "${wine_env[@]}"
    smoke_stop
    echo "  Programs for $SMOKE_PE_ARCHS run and load their Direct3D trees."
}

# check_rules_file <env-command>...: run cmd.exe in the booted throwaway prefix
# with a rule in WINE_COMPATDB and one in the file WINE_COMPATDB_FILE names, and
# exit unless compatdb.so reads both without a warning, logs the path and
# applies each rule with the label of its own source. Then the same with the
# file alone, and with a rule for a Steam app id: wine builds the first
# process's environment block from the unix environment, so SteamAppId in the
# run's environment reaches the block the library reads.
check_rules_file() {
    local file="$TMP_DIR/compatdb-rules" log="$TMP_DIR/rules-both.log" want
    time_mark "smoke: rules file"
    echo "  Reading rules from WINE_COMPATDB and WINE_COMPATDB_FILE..."
    printf 'exe=cmd.exe;gcmouse=false\n' >"$file"
    run_limited 120 "$log" "$@" WINE_COMPATDB='exe=cmd.exe;dpi_aware=false' \
        WINE_COMPATDB_FILE="$file" "$WINE_DIR/bin/wine" cmd /c exit
    smoke_check "cmd.exe with a rule from each source" 120 "$log"
    check_rules_read "cmd.exe with a rule from each source" "$log"
    for want in "compatdb:   WINE_COMPATDB_FILE = $file" \
        "compatdb:   gcmouse = false, WINE_COMPATDB_FILE line 1" \
        "compatdb:   dpi_aware = false, WINE_COMPATDB line 1"; do
        if ! grep -qF "$want" "$log"; then
            echo "Error: compatdb.so did not report '$want'"
            grep "compatdb:" "$log" || echo "  (no compatdb lines at all)"
            smoke_stop
            exit 1
        fi
    done

    echo "  Reading a rule from WINE_COMPATDB_FILE alone..."
    log="$TMP_DIR/rules-file.log"
    run_limited 120 "$log" "$@" WINE_COMPATDB_FILE="$file" "$WINE_DIR/bin/wine" cmd /c exit
    smoke_check "cmd.exe with a rule from a file" 120 "$log"
    check_rules_read "cmd.exe with a rule from a file" "$log"
    for want in "compatdb:   WINE_COMPATDB_FILE = $file" \
        "compatdb:   gcmouse = false, WINE_COMPATDB_FILE line 1"; do
        if ! grep -qF "$want" "$log"; then
            echo "Error: compatdb.so did not report '$want'"
            grep "compatdb:" "$log" || echo "  (no compatdb lines at all)"
            smoke_stop
            exit 1
        fi
    done

    echo "  Matching a rule by a Steam app id..."
    log="$TMP_DIR/steam-app.log"
    printf 'exe=steam:440;gcmouse=false\n' >"$file"
    run_limited 120 "$log" "$@" WINE_COMPATDB_FILE="$file" SteamAppId=440 \
        "$WINE_DIR/bin/wine" cmd /c exit
    smoke_check "cmd.exe with a rule for a Steam app id" 120 "$log"
    check_rules_read "cmd.exe with a rule for a Steam app id" "$log"
    for want in "compatdb:   SteamAppId = 440" \
        "compatdb:   gcmouse = false, WINE_COMPATDB_FILE line 1"; do
        if ! grep -qF "$want" "$log"; then
            echo "Error: compatdb.so did not report '$want'"
            grep "compatdb:" "$log" || echo "  (no compatdb lines at all)"
            smoke_stop
            exit 1
        fi
    done
}

# check_child_env_runs <env-command>...: build smoke/childenv.c for x86_64 and
# i686 and run it in the booted throwaway prefix, once as it is and once with
# FEX_X87REDUCEDPRECISION=0 exported. Exit with the log unless the child it
# starts with an environment block without that variable gets the value and the
# x87 precision of the program: compatdb's built-in default, reduced, and the
# exported value, full. Only the child's unix environment, which Wine starts it
# with, still has the value, and compatdb.so has to put it into the block, where
# FEX reads it, and log that. Clean runs took 0.1 to 0.3 seconds on a current
# Mac with the wineserver already running, as here, and small programs take up
# to 4 times as long on a hosted runner, so the limit is 3 seconds.
check_child_env_runs() {
    local arch log value precision want cmd
    for arch in x86_64 i686; do
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$TMP_DIR/childenv-$arch.exe" "$REPO_DIR/smoke/childenv.c"
        for value in 1 0; do
            precision=reduced
            log="$TMP_DIR/childenv-$arch.log"
            cmd=("$@")
            if [ "$value" = 0 ]; then
                precision=full
                cmd+=(FEX_X87REDUCEDPRECISION=0)
            fi
            time_mark "smoke: childenv.exe $arch (FEX_X87REDUCEDPRECISION=$value)"
            echo "  Running childenv.exe for $arch (FEX_X87REDUCEDPRECISION=$value)..."
            run_limited 3 "$log" "${cmd[@]}" "$WINE_DIR/bin/wine" "$TMP_DIR/childenv-$arch.exe"
            smoke_check "childenv.exe for $arch (FEX_X87REDUCEDPRECISION=$value)" 3 "$log"
            for want in "wine-build smoke test: $arch childenv parent: FEX_X87REDUCEDPRECISION=$value x87 $precision" \
                "wine-build smoke test: $arch childenv child: FEX_X87REDUCEDPRECISION=$value x87 $precision" \
                "compatdb:   env FEX_X87REDUCEDPRECISION=1, built-in: left alone, the unix environment has FEX_X87REDUCEDPRECISION=$value, which goes into the environment block"; do
                if ! grep -qF "$want" "$log"; then
                    echo "Error: childenv.exe for $arch (FEX_X87REDUCEDPRECISION=$value) did not log '$want'"
                    cat "$log"
                    smoke_stop
                    exit 1
                fi
            done
            grep "wine-build smoke test: $arch childenv" "$log" | sed 's/^/    /'
        done
    done
}

# check_d3d_devices <env-command>...: build smoke/d3ddevice.c for i686,
# x86_64 and aarch64 (build_d3ddevice) and run it in the booted throwaway
# prefix once per Direct3D implementation and renderer that a value of a
# compatdb rule gives it (d3d_device_run). Each run must create its device,
# clear a render target and read the clear color back, log the trees and
# settings of its rule with their source, read the rule without a warning
# and load the DLLs of its stack. The runs:
#
# - D3D9 on mtld3d, under the built-in rules, and on wined3d (d3d9=wined3d)
#   on Zink, on Apple's OpenGL (opengl=cgl) and on wined3d's Vulkan
#   renderer (wined3d=vulkan); for x86_64 also wined3d=gl with
#   WINE_D3D_CONFIG=renderer=vulkan exported, which the rule must override.
# - D3D11 on wined3d (dxgi=wined3d) on the three renderers, at feature level
#   11_1 on Zink and 9_3 on Apple's OpenGL, and for aarch64 on DXMT, the
#   default; check_dxmt_runs covers the other arches.
# - D3D10 and D3D10.1 on DXMT and on wined3d on Zink and on
#   Vulkan, and D3D10.1 at 9_3 on wined3d on Apple's OpenGL: wined3d's
#   OpenGL adapter needs ARB_polygon_offset_clamp, core only in OpenGL 4.6,
#   for 10_0, and Apple's stops at 4.1.
# - DirectDraw's HAL device, always on wined3d, on the three renderers.
# - D3D8, i686 only: on mtld3d with no rule and with d3d8=mtld3d, and on
#   wined3d under each rule that gives the process Wine's d3d8.dll instead:
#   d3d8=wined3d, d3d8=default, d3d9=wined3d, d3d9=wined3d;d3d8=mtld3d and
#   d3d9=default (d3d9=mtld3d resolves as no rule and
#   d3d8=wined3d;d3d9=wined3d as d3d8=wined3d), each matching its whole d3d8
#   line, which names the rule and, when the process asked for mtld3d's D3D8,
#   why it did not get it; then d3d8=wined3d on Apple's OpenGL and on Vulkan.
#
# A +loaddll line names a builtin by its placeholder in system32 or
# syswow64, not by the tree it came from, so the DLLs a tree's modules
# import tell the trees apart: only mtld3d's d3d9.dll and d3d8.dll import
# mtld3d.dll, Wine's import wined3d.dll alone, and only DXMT's load
# winemetal.dll. A run on mtld3d must not load wined3d.dll, and a D3D8 run on
# wined3d no mtld3d.dll. wined3d's Vulkan renderer is opt-in, and
# <env-command> drops the caller's WINE_D3D_CONFIG, so the runs on its
# OpenGL renderer must not report it.
#
# What a Mac lacks changes the runs (smoke_test's probes). DXMT and
# wined3d's Vulkan renderer need a Metal 4 GPU (metal4_probe); without one
# their runs are skipped. wined3d on the built-in opengl=egl needs Zink,
# which also runs only on a Metal 4 GPU (ZINK_GL), and on opengl=cgl an
# accelerated Apple renderer (gl_probe); without them each such run must
# fail the way the missing renderer makes it fail (d3d_device_no_gl). mtld3d
# needs only a GPU of the Apple2 family, which the CI runner's virtual one
# is, so its runs happen everywhere.
check_d3d_devices() {
    local arch from note d3d9 dxgi dxmt vulkan
    for arch in i686 x86_64 aarch64; do
        build_d3ddevice "$arch"
    done
    d3d9="compatdb: .*d3d9 = wined3d (from [^)]*), WINE_COMPATDB line 1\$"
    dxgi="compatdb: .*dxgi = wined3d (from [^)]*), WINE_COMPATDB line 1\$"
    dxmt="compatdb: .*dxgi = $DXGI_DEFAULT (from [^)]*), built-in\$"
    vulkan="compatdb: .*wined3d = vulkan, WINE_COMPATDB line 1\$"
    for arch in x86_64 i686 aarch64; do
        d3d_device_run "$arch" d3d9 mtld3d "" "" "mtld3d.dll !wined3d.dll" \
            "compatdb: .*d3d9 = mtld3d (from [^)]*), built-in\$" -- "$@"
        d3d_device_run "$arch" d3d9 zink d3d9=wined3d "" wined3d.dll "$d3d9" -- "$@"
        d3d_device_run "$arch" d3d9 cgl "d3d9=wined3d;opengl=cgl" "" wined3d.dll "$d3d9" -- "$@"
        d3d_device_run "$arch" d3d9 vulkan "d3d9=wined3d;wined3d=vulkan" "" wined3d.dll \
            "$d3d9" "$vulkan" -- "$@"
        d3d_device_run "$arch" d3d11 zink dxgi=wined3d "" wined3d.dll "$dxgi" -- "$@"
        d3d_device_run "$arch" d3d11 cgl "dxgi=wined3d;opengl=cgl" "" wined3d.dll "$dxgi" -- "$@"
        d3d_device_run "$arch" d3d11 vulkan "dxgi=wined3d;wined3d=vulkan" "" wined3d.dll \
            "$dxgi" "$vulkan" -- "$@"
        d3d_device_run "$arch" d3d10 dxmt "" "" "d3d10.dll d3d10_1.dll winemetal.dll" "$dxmt" \
            -- "$@"
        d3d_device_run "$arch" d3d10 zink dxgi=wined3d "" "d3d10.dll d3d10_1.dll wined3d.dll" \
            "$dxgi" -- "$@"
        d3d_device_run "$arch" d3d10 vulkan "dxgi=wined3d;wined3d=vulkan" "" \
            "d3d10.dll d3d10_1.dll wined3d.dll" "$dxgi" "$vulkan" -- "$@"
        d3d_device_run "$arch" "d3d10 9_3" cgl "dxgi=wined3d;opengl=cgl" "" \
            "d3d10_1.dll wined3d.dll" "$dxgi" -- "$@"
        d3d_device_run "$arch" ddraw zink "" "" wined3d.dll -- "$@"
        d3d_device_run "$arch" ddraw cgl opengl=cgl "" wined3d.dll -- "$@"
        d3d_device_run "$arch" ddraw vulkan wined3d=vulkan "" wined3d.dll "$vulkan" -- "$@"
    done
    d3d_device_run x86_64 d3d9 zink "d3d9=wined3d;wined3d=gl" WINE_D3D_CONFIG=renderer=vulkan \
        wined3d.dll "$d3d9" "compatdb: .*wined3d = gl, WINE_COMPATDB line 1\$" \
        "compatdb: .*env WINE_D3D_CONFIG=renderer=gl, WINE_COMPATDB line 1: set\$" \
        "err:winediag:.*Using the OpenGL renderer\." -- "$@"
    d3d_device_run aarch64 d3d11 dxmt "" "" winemetal.dll "$dxmt" -- "$@"

    d3d_device_run i686 d3d8 mtld3d "" "" "d3d8.dll mtld3d.dll !wined3d.dll" \
        "compatdb: .*d3d8 = mtld3d (from [^)]*), built-in\$" "compatdb: .*d3d9 = mtld3d (from" \
        -- "$@"
    d3d_device_run i686 d3d8 mtld3d d3d8=mtld3d "" "d3d8.dll mtld3d.dll !wined3d.dll" \
        "compatdb: .*d3d8 = mtld3d (from [^)]*), WINE_COMPATDB line 1\$" \
        "compatdb: .*d3d9 = mtld3d (from" -- "$@"
    from="compatdb: .*d3d8 = wined3d (from [^)]*), "
    note=": mtld3d needs d3d9 = mtld3d, the process has d3d9 = wined3d\$"
    d3d_device_run i686 d3d8 zink d3d8=wined3d "" "wined3d.dll !mtld3d.dll" \
        "${from}WINE_COMPATDB line 1\$" -- "$@"
    d3d_device_run i686 d3d8 zink d3d8=default "" "wined3d.dll !mtld3d.dll" \
        "${from}unset (upstream: wined3d), reset by WINE_COMPATDB line 1\$" -- "$@"
    d3d_device_run i686 d3d8 zink d3d9=wined3d "" "wined3d.dll !mtld3d.dll" \
        "${from}built-in$note" "$d3d9" -- "$@"
    d3d_device_run i686 d3d8 zink "d3d9=wined3d;d3d8=mtld3d" "" "wined3d.dll !mtld3d.dll" \
        "${from}WINE_COMPATDB line 1$note" "$d3d9" -- "$@"
    d3d_device_run i686 d3d8 zink d3d9=default "" "wined3d.dll !mtld3d.dll" \
        "${from}built-in$note" \
        "compatdb: .*d3d9 = wined3d (from [^)]*), unset (upstream: wined3d), reset by WINE_COMPATDB line 1\$" \
        -- "$@"
    d3d_device_run i686 d3d8 cgl "d3d8=wined3d;opengl=cgl" "" "wined3d.dll !mtld3d.dll" \
        "${from}WINE_COMPATDB line 1\$" -- "$@"
    d3d_device_run i686 d3d8 vulkan "d3d8=wined3d;wined3d=vulkan" "" "wined3d.dll !mtld3d.dll" \
        "${from}WINE_COMPATDB line 1\$" "$vulkan" -- "$@"
}

# build_d3ddevice <arch>: build smoke/d3ddevice.c for <arch> into
# $TMP_DIR/d3ddevice-<arch>.exe. The program is linked from one object per
# part (its header says why), the D3D8 part only for i686.
build_d3ddevice() {
    local arch="$1" cc part objs=()
    cc="$MINGW_DIR/bin/$arch-w64-mingw32-clang"
    for part in PART_MAIN PART_D3D9 PART_DDRAW PART_D3D8; do
        if [ "$part" = PART_D3D8 ] && [ "$arch" != i686 ]; then
            continue
        fi
        "$cc" -O2 -c -DSMOKE_PART="$part" -o "$TMP_DIR/d3ddevice-$arch-$part.o" \
            "$REPO_DIR/smoke/d3ddevice.c"
        objs+=("$TMP_DIR/d3ddevice-$arch-$part.o")
    done
    "$cc" -O2 -o "$TMP_DIR/d3ddevice-$arch.exe" "${objs[@]}" -ldxguid -luuid
}

# d3d_device_run <arch> <mode> <stack> <settings> <env> <loads> <line>... --
# <env-command>...: run the d3ddevice.exe for <arch> in <mode> (a mode and
# its argument, such as "d3d10 9_3") with a WINE_COMPATDB rule for it made
# of <settings>, or none when that is empty, and with the variable
# assignment <env>, unless empty, added to <env-command>. Exit unless it
# created each device of the mode, at feature level 9_3 on Apple's OpenGL and
# 11_1 elsewhere for d3d11, and read the clear color back from it, or failed
# as d3d_device_no_gl expects, and in both cases logged a line that matches
# each <line>, loaded each DLL of <loads> and none of those it names with a
# leading "!". The <line>s are compatdb's, the loader's and wined3d's, which
# a run without a renderer logs too. <stack> is what it must run on and
# what that needs on this Mac: mtld3d, which every Mac has; dxmt
# and vulkan (wined3d's Vulkan renderer), skipped without a Metal 4 GPU;
# zink (wined3d through the built-in opengl=egl) and cgl (wined3d on
# Apple's OpenGL), where a Mac without Zink or an accelerated Apple renderer
# must fail as d3d_device_no_gl expects. The wined3d stacks also check what
# compatdb handed to winemac.drv and the renderer wined3d reports.
# The run has wgl's trace on for macdrv_OpenGLInit's line, which names the
# OpenGL it took; wgl's other trace lines are left out of the log. A clean
# run took at most 1.3 seconds on a Mac with a Metal 4 GPU, and small
# programs take up to 4 times as long on a hosted runner; the limit is 15
# seconds, and the program's own watchdog ends a step that makes no progress
# for 5 seconds with status 3 and the step's name.
d3d_device_run() {
    local arch="$1" mode="$2" stack="$3" settings="$4" env="$5" loads="$6"
    local exe="$TMP_DIR/d3ddevice-$arch.exe" debug=-all,+loaddll,err+winediag,err+wgl,trace+wgl
    local args api apis lines=() not=() cmd rule label name log nogl="" dll want level
    shift 6
    while [ "$1" != -- ]; do
        lines+=("$1")
        shift
    done
    shift
    read -r -a args <<<"$mode"
    rule="${settings:-no rule}"
    if [ -n "$env" ]; then
        rule+=", $env"
    fi
    label="d3ddevice.exe $mode for $arch ($rule)"
    name="${mode// /-}-${settings:-none}"
    log="$TMP_DIR/d3ddevice-$arch-${name//[;=]/-}.log"
    case "$stack" in
        dxmt|vulkan)
            if [ "$METAL4" -eq 0 ]; then
                echo "  Skipping $label: no Metal 4 GPU."
                return 0
            fi
            ;;
        zink)
            lines+=("compatdb: .*opengl = egl, built-in\$")
            if [ "$ZINK_GL" -eq 0 ]; then
                nogl=egl
            fi
            ;;
        cgl)
            lines+=("compatdb: .*opengl = cgl, WINE_COMPATDB line 1\$"
                    "trace:wgl:macdrv_OpenGLInit using Apple OpenGL (compatdb value 0)\$")
            if [ "$ACCEL_GL" -eq 0 ]; then
                nogl=cgl
            fi
            ;;
    esac
    case "$stack" in
        vulkan) lines+=("err:winediag:.*Using the Vulkan renderer\.") ;;
        zink|cgl) not+=("err:winediag:.*Using the Vulkan renderer\.") ;;
    esac
    for dll in $loads; do
        want="${dll#!}"
        want="trace:loaddll:.* Loaded L\".*${want//./\\.}\" at "
        if [ "${dll:0:1}" = "!" ]; then
            not+=("$want")
        else
            lines+=("$want")
        fi
    done

    cmd=("$@")
    if [ -n "$settings" ]; then
        cmd+=(WINE_COMPATDB="exe=${exe##*/};$settings")
    fi
    if [ -n "$env" ]; then
        cmd+=("$env")
    fi
    time_mark "smoke: $label"
    case "$nogl" in
        egl)
            echo "  Running $label, which must get no OpenGL without Zink..."
            debug+=",warn+wgl,err+d3d"
            ;;
        cgl)
            echo "  Running $label, which must find no accelerated Apple OpenGL renderer..."
            debug+=",warn+wgl,err+d3d"
            ;;
        *) echo "  Running $label..." ;;
    esac
    run_limited 15 "$log.full" "${cmd[@]}" WINEDEBUG="$debug" "$WINE_DIR/bin/wine" "$exe" "${args[@]}"
    awk '!/:trace:wgl:/ || /:trace:wgl:macdrv_OpenGLInit /' "$log.full" >"$log"
    if [ -n "$nogl" ]; then
        d3d_device_no_gl "$arch" "${args[0]}" "$nogl" "$label" "$log"
    else
        smoke_check "$label" 15 "$log"
        level=11_1
        if [ "$stack" = cgl ]; then
            level=9_3
        fi
        case "$mode" in
            d3d10)
                apis="d3d10 d3d10_1"
                lines+=("wine-build smoke test: $arch d3d10 device on "
                        "wine-build smoke test: $arch d3d10_1 device at feature level 10_1 on ")
                ;;
            "d3d10 9_3")
                apis=d3d10_1
                lines+=("wine-build smoke test: $arch d3d10_1 device at feature level 9_3 on ")
                ;;
            d3d11)
                apis=d3d11
                lines+=("wine-build smoke test: $arch d3d11 device at feature level $level on ")
                ;;
            ddraw)
                apis=ddraw
                lines+=("wine-build smoke test: $arch ddraw HAL device on ")
                ;;
            *)
                apis="$mode"
                lines+=("wine-build smoke test: $arch $mode device on ")
                ;;
        esac
        for api in $apis; do
            lines+=("wine-build smoke test: $arch $api reads back the clear color 0xff3366cc[^0-9a-f]*\$")
        done
        if [ "$stack" = zink ]; then
            not+=("compatdb asks for Mesa's EGL, but ")
        fi
    fi
    check_rules_read "$label" "$log"
    for want in "${lines[@]}"; do
        if ! grep -q "$want" "$log"; then
            echo "Error: $label did not print '$want'"
            print_wined3d_log "$log"
            smoke_stop
            exit 1
        fi
    done
    for want in "${not[@]}"; do
        if grep -q "$want" "$log"; then
            echo "Error: $label printed '$want':"
            grep "$want" "$log"
            print_wined3d_log "$log"
            smoke_stop
            exit 1
        fi
    done
    grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
}

# d3d_device_no_gl <arch> <mode> <kind> <label> <log>: exit with <log> unless
# the run <label> of d3ddevice.exe for <arch> in <mode> failed the way a Mac
# without the OpenGL of <kind> makes it fail: with status 1, after
# winemac.drv said that compatdb asked for Mesa's EGL, which did not start
# (egl), or, on Apple's OpenGL, that the request for an accelerated
# renderer failed with kCGLBadPixelFormat (10002) and wined3d then got no
# OpenGL context for its adapter (cgl), and after the program's line for the
# mode's step that found no device: Direct3DCreate8 or Direct3DCreate9
# returning NULL, dxgi.dll finding no adapter, or DirectDraw, which falls
# back to wined3d's no3d adapter, refusing a HAL device after winediag's
# line. winemac.drv must not have failed to load OpenGL (an error of
# macdrv_OpenGLInit), which fails earlier and with other messages. That
# still shows that the mode's DLLs, wined3d and winemac.drv all load; only
# the renderer is missing.
d3d_device_no_gl() {
    local arch="$1" mode="$2" kind="$3" label="$4" log="$5" want wants=()
    case "$kind" in
        egl) wants+=("err:winediag:.*compatdb asks for Mesa's EGL, but .*; OpenGL is disabled") ;;
        cgl)
            # Only text without a digit, CGL's name for the error, may follow
            # its number, so that an error such as 100020 does not count.
            wants+=("warn:wgl:init_context CGLChoosePixelFormat() failed with error 10002[^0-9]*\$"
                    "err:d3d:wined3d_adapter_gl_init Failed to get a GL context")
            ;;
    esac
    case "$mode" in
        d3d8|d3d9)
            wants+=("wine-build smoke test: $arch Direct3DCreate${mode#d3d} failed: wined3d has no adapter")
            ;;
        d3d10|d3d11)
            wants+=("wine-build smoke test: $arch $mode found no adapter: CreateDXGIFactory failed, 0x887a0004[^0-9a-f]*\$")
            ;;
        ddraw)
            wants+=("err:winediag:.*The application wants to create a Direct3D device, but the current DirectDrawRenderer does not support this\."
                    "wine-build smoke test: $arch ddraw has no HAL device")
            ;;
    esac
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: $label did not exit within 15 seconds"
    elif [ "$RUN_STATUS" -ne 1 ]; then
        echo "Error: $label exited with status $RUN_STATUS, not 1, though this Mac has no"
        echo "renderer for it"
    elif grep -q "err:wgl:macdrv_OpenGLInit" "$log"; then
        echo "Error: winemac.drv could not load OpenGL in $label"
    else
        for want in "${wants[@]}"; do
            if ! grep -q "$want" "$log"; then
                echo "Error: $label did not fail with the line '$want'"
                print_wined3d_log "$log"
                smoke_stop
                exit 1
            fi
        done
        check_freetype "$label" "$log"
        echo "    No renderer for wined3d ($kind), and no device (status 1)."
        return 0
    fi
    print_wined3d_log "$log"
    smoke_stop
    exit 1
}

# print_wined3d_log <log>: print <log> without winemac.drv's warnings about
# each GL function it did not find, which run to thousands of lines when its
# OpenGL does not start.
print_wined3d_log() {
    local skip=':warn:wgl:display_funcs_init [^ ]* not found\.'
    grep -v "$skip" "$1" || true
    echo "(left out: $(grep -c "$skip" "$1" || true) lines of display_funcs_init's 'not found.' warnings)"
}

# check_wined3d_cs_runs <env-command>...: build smoke/wined3dcs.c for x86_64
# and aarch64 and run it in the booted throwaway prefix, with wined3d's errors
# in the log, and exit unless it ran its 10 seconds of commands through fresh
# command stream queues without a stall, a fault or an "Invalid opcode" (the
# program's header says why). i686 is left out: its wined3d runs under FEX's
# hardware TSO, where the stale read cannot happen. wined3d needs an OpenGL
# context for its command stream thread, which winemac.drv gets from Zink
# (ZINK_GL) through compatdb's opengl=egl and otherwise only from an
# accelerated Apple renderer, through the opengl=cgl that smoke_test puts
# into GL_SETTING, so on a Mac with neither the check is left out. The
# program fails with status 4 when wined3d runs without a command stream
# thread, which it does on the no3d adapter ddraw falls back to when OpenGL
# fails; the run must also get Zink through EGL where this Mac has it
# (check_egl_used), and compatdb.so must read its rule. The program's
# watchdog ends a stall after 3 seconds; the limit only catches a hang of Wine
# itself. A clean run took at most 12 seconds, its 10 seconds of commands
# included; the limit is three times that.
check_wined3d_cs_runs() {
    local arch exe log want
    if [ "$ZINK_GL" -eq 0 ] && [ "$ACCEL_GL" -eq 0 ]; then
        echo "  Skipping wined3dcs.exe: no OpenGL context for wined3d on this Mac."
        return 0
    fi
    for arch in x86_64 aarch64; do
        exe="$TMP_DIR/wined3dcs-$arch.exe"
        log="$TMP_DIR/wined3dcs-$arch.log"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/wined3dcs.c" -lddraw -ldxguid
        time_mark "smoke: wined3dcs.exe $arch"
        echo "  Running wined3dcs.exe for $arch..."
        run_limited 36 "$log" "$@" WINEDEBUG=-all,err+d3d,err+winediag,err+wgl \
            WINE_COMPATDB="exe=$(basename "$exe")$GL_SETTING" "$WINE_DIR/bin/wine" "$exe"
        check_egl_used "wined3dcs.exe for $arch" "$log"
        smoke_check "wined3dcs.exe for $arch" 36 "$log"
        check_rules_read "wined3dcs.exe for $arch" "$log"
        want="wine-build smoke test: $arch wined3d command stream ran "
        if ! grep -q "$want" "$log" || grep -q "Invalid opcode" "$log"; then
            echo "Error: wined3dcs.exe for $arch did not run its commands cleanly"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "$want" "$log" | sed 's/^/    /'
    done
}

# check_vulkan_runs <env-command>...: build smoke/vulkan.c for x86_64 and
# i686 and run it in the booted throwaway prefix, and exit unless each finds
# a Vulkan device that offers VK_EXT_transform_feedback, one of the features
# our KosmicKrisp always advertises, with no MESA_KK_EXPERIMENTAL set (the
# caller's is dropped). Headless: the program creates no surface. The
# device is found through vulkan-1.dll, winevulkan, the loader win32u.so
# loads from lib/external and the manifest in share/vulkan/icd.d, which
# ntdll names in VK_DRIVER_FILES since <env-command> drops the caller's VK_*
# variables. On a Mac without a Metal 4 GPU (METAL4=0, see metal4_probe)
# KosmicKrisp finds no device, so each run must fail the way a missing
# device makes it fail (check_vulkan_no_gpu) instead.
check_vulkan_runs() {
    local arch exe log want
    for arch in x86_64 i686; do
        exe="$TMP_DIR/vulkan-$arch.exe"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/vulkan.c"
        time_mark "smoke: vulkan.exe $arch"
        if [ "$METAL4" -eq 0 ]; then
            check_vulkan_no_gpu "$arch" "$exe" "$@"
            continue
        fi
        echo "  Running vulkan.exe for $arch..."
        log="$TMP_DIR/vulkan-$arch.log"
        run_limited 120 "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
        smoke_check "vulkan.exe for $arch" 120 "$log"
        want="wine-build smoke test: $arch vulkan device "
        if ! grep -q "$want" "$log"; then
            echo "Error: vulkan.exe for $arch did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
    done
}

# check_vulkan_no_gpu <arch> <exe> <env-command>...: run the vulkan.exe
# <exe> for <arch> as check_vulkan_runs does, on a Mac without a Metal 4
# GPU, with the Vulkan loader's errors, warnings and driver search in the
# log, and exit unless it failed as vulkan_no_gpu describes and had
# FreeType. That still shows that vulkan-1.dll, winevulkan, the loader, the
# manifest and the driver all load; only the device is missing.
check_vulkan_no_gpu() {
    local arch="$1" exe="$2" log
    shift 2
    echo "  Running vulkan.exe for $arch, which must find the bundled driver and no GPU..."
    log="$TMP_DIR/vulkan-$arch.log"
    run_limited 120 "$log" "$@" VK_LOADER_DEBUG=error,warn,driver "$WINE_DIR/bin/wine" "$exe"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: vulkan.exe for $arch did not exit within 120 seconds"
    elif [ "$RUN_STATUS" -eq 0 ]; then
        echo "Error: vulkan.exe for $arch found a Vulkan device, though smoke/metal4.m found no Metal 4 GPU"
    elif ! vulkan_no_gpu "$arch" "$RUN_STATUS" "$log"; then
        echo "Error: vulkan.exe for $arch failed (status $RUN_STATUS), but not with vkCreateInstance"
        echo "result -3 after the Vulkan loader read the bundled manifest and found no GPU"
    else
        check_freetype "vulkan.exe for $arch" "$log"
        grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
        echo "    The Vulkan loader read the bundled manifest, and the driver found no GPU."
        return 0
    fi
    cat "$log"
    smoke_stop
    exit 1
}

# vulkan_no_gpu <arch> <status> <log>: succeed when the vulkan.exe for
# <arch> exited with <status> 1 after printing in <log> that vkCreateInstance
# returned -3 (VK_ERROR_INITIALIZATION_FAILED), and the Vulkan loader's
# debug output in <log> says it read the bundled KosmicKrisp manifest and
# found no valid GPU. The loader only reaches that point with a driver
# loaded: one that does not load, or a manifest it cannot find, leaves it
# with no driver at all, which is another result and another message.
vulkan_no_gpu() {
    local arch="$1" status="$2" log="$3" want
    [ "$status" -eq 1 ] || return 1
    # The number has to end the line, so that a result such as -30 does not
    # count; Wine's text-mode output may end the line with a CR.
    for want in "wine-build smoke test: $arch vkCreateInstance failed, result -3[^0-9]*\$" \
                "Found ICD manifest file .*/share/vulkan/icd\.d/kosmickrisp_mesa_icd\.aarch64\.json" \
                "Failed to detect any valid GPUs"; do
        grep "$want" "$log" >/dev/null || return 1
    done
}

# The value of the key dxgi the built-in rules give every program.
DXGI_DEFAULT=${DXGI_VALUES%% *}

# d3d12_values: print the values of the key dxgi (DXGI_VALUES) that give a
# 64-bit process D3D12, the default first.
d3d12_values() {
    local value
    for value in $DXGI_VALUES; do
        if [ "$value" != wined3d ]; then printf '%s ' "$value"; fi
    done
}

# dxgi_rule <value> <exe> [<settings>]: set DXGI_RULE to the environment
# assignment a run of <exe> (a file name) with the value <value> of the key
# dxgi needs, and DXGI_WANT to the compatdb.so line that shows it got that
# value. For the default, which the built-in rule gives every program, that
# is no rule, or a rule with only <settings> (";key=value..."), and the line
# names whatever source; for another value it is a WINE_COMPATDB rule that
# names <value> for <exe>, and the line has to name that rule.
dxgi_rule() {
    local impl="$1" exe="$2" settings="${3:-}"
    DXGI_RULE=()
    DXGI_WANT="compatdb: .*dxgi = $impl (from"
    if [ "$impl" != "$DXGI_DEFAULT" ]; then
        settings=";dxgi=$impl$settings"
        DXGI_WANT="$DXGI_WANT .*), WINE_COMPATDB line 1"
    fi
    if [ -n "$settings" ]; then
        DXGI_RULE=(WINE_COMPATDB="exe=$exe$settings")
    fi
}

# check_d3d12_runs <impl> <env-command>...: build smoke/d3d12.c for x86_64,
# i686 and aarch64 and run it in the booted throwaway prefix with dxgi=<impl>
# (dxgi_rule), and exit unless each goes through every step. With dxmt-vkd3d
# D3D12 is vkd3d-proton: vkd3d-proton's devices on DXMT's
# adapter, a swapchain DXMT presents for a visible window, a clear read
# back, resizes, a frame latency handle, the swapchains Windows refuses, and
# a committed texture with D3D12_HEAP_FLAG_SHARED and a request for its
# shared handle, which may fail but must not crash, and more timestamp query
# heaps than Metal has counter heaps for a process, written once before the
# first resolve and once with a resolve after each heap, with values that do
# not decrease in the order written, and a reserved BC7 texture with memory
# for one tile, which vkd3d-proton must not have backed in full (its log line
# "Sparse is not supported for vk_format"), and every mip of reserved BC1 and
# BC7 textures, their tile shape and a CopyTiles, also of sizes Metal loses
# mips of in sparse textures, which vkd3d-proton has to back in full. The log
# must also show vkd3d-proton's report that it releases the frame latency
# handle of the waitable swapchain once the GPU has completed a present, which
# says the thread that does it started, and the step that waits on that handle
# each frame has to pass for the run to finish. A compute shader has to count
# the bits of sign-extended 16-bit values and of masks right, and one in DXIL
# of Mesa's compiler, which Godot ships, has to give the right words. A pixel
# shader at 1 and 4 samples has to get its coverage as an integer (#640) and
# its centroids where WARP has them, also with a sample mask (#612) and for
# SV_Position (#672). A sum of two selected values in DXBC has to keep both
# (#685).
# vkd3d-proton reaches KosmicKrisp through winevulkan and the bundled loader,
# as vulkan.exe does. On a Mac without a Metal 4 GPU (METAL4=0, see
# metal4_probe) KosmicKrisp has no device, so each run must fail creating its
# first device instead (check_d3d12_no_gpu).
#
# With dxmt-mullion D3D12 is Mullion's own on Metal, the same steps
# without vkd3d-proton. The runs there add +loaddll to WINEDEBUG, and the log
# must show that the D3D12 the program ran on is Mullion's
# (mullion_d3d12_log_problems) and have no line of vkd3d-proton's. Each run
# passes the value to d3d12.exe: Mullion gives timestamps written with
# no work between them the end of the same pass, so there a query heap
# may hold one value. Without a Metal 4 GPU Mullion still has a Metal device
# (check_d3d12_mullion_no_metal4).
#
# D3D12 is 64-bit only on every tree (Step 5 checks that no i386 d3d12.dll
# is installed), so the i686 run must stop at d3d12.dll, which fails to
# load with 126 (ERROR_MOD_NOT_FOUND, check_d3d12_absent).
#
# The x86_64 program runs twice on vkd3d-proton: the second process has to get
# every shader from KosmicKrisp's disk cache.
check_d3d12_runs() {
    local impl="$1" arch exe log want loaddll=()
    shift
    [ "$impl" = dxmt-vkd3d ] || loaddll=(WINEDEBUG=-all,+loaddll)
    for arch in x86_64 i686 aarch64; do
        exe="$TMP_DIR/d3d12-$arch.exe"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/d3d12.c"
        time_mark "smoke: d3d12.exe $arch on $impl"
        dxgi_rule "$impl" "$(basename "$exe")"
        if [ "$arch" = i686 ]; then
            check_d3d12_absent "$impl" "$arch" "$exe" "$@" "${DXGI_RULE[@]}"
            continue
        fi
        if [ "$METAL4" -eq 0 ]; then
            case "$impl" in
                dxmt-vkd3d) check_d3d12_no_gpu "$arch" "$exe" "$@" ;;
                *) check_d3d12_mullion_no_metal4 "$arch" "$exe" "$@" "${DXGI_RULE[@]}" "${loaddll[@]}" ;;
            esac
            continue
        fi
        echo "  Running d3d12.exe for $arch on $impl..."
        log="$TMP_DIR/d3d12-$arch-$impl.log"
        run_limited 120 "$log" "$@" "${DXGI_RULE[@]}" "${loaddll[@]}" "$WINE_DIR/bin/wine" "$exe" "$impl"
        smoke_check "d3d12.exe for $arch on $impl" 120 "$log"
        if [ "$impl" = dxmt-mullion ] && ! mullion_d3d12_log_problems "$log" > "$log.problems"; then
            echo "Error: the log of d3d12.exe for $arch on dxmt-mullion does not show Mullion's D3D12:"
            sed 's/^/  /' "$log.problems"
            cat "$log"
            smoke_stop
            exit 1
        fi
        check_rules_read "d3d12.exe for $arch on $impl" "$log"
        for want in "wine-build smoke test: $arch d3d12 works on " "$DXGI_WANT" \
                    "vkd3d-proton:.*Releasing the frame latency handle when the GPU has completed a present"; do
            [ "$impl" = dxmt-vkd3d ] || [ "${want#vkd3d-proton:}" = "$want" ] || continue
            if ! grep -q "$want" "$log"; then
                echo "Error: d3d12.exe for $arch on $impl did not print '$want'"
                cat "$log"
                smoke_stop
                exit 1
            fi
        done
        if grep -q "Sparse is not supported for vk_format" "$log"; then
            echo "Error: vkd3d-proton backed the reserved BC7 texture of d3d12.exe for $arch with full memory"
            cat "$log"
            smoke_stop
            exit 1
        fi
        if [ "$impl" != dxmt-vkd3d ] && grep -q "vkd3d-proton:" "$log"; then
            echo "Error: d3d12.exe for $arch on $impl ran on vkd3d-proton"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
        if [ "$impl" = dxmt-vkd3d ]; then
            echo "    vkd3d-proton: $(grep -m 1 -o "Releasing the frame latency handle when the GPU has completed a present" "$log")"
        fi
        if [ "$impl" = dxmt-vkd3d ] && [ "$arch" = x86_64 ]; then
            log="$TMP_DIR/d3d12-$arch-again.log"
            run_limited 120 "$log" "$@" MESA_SHADER_CACHE_SHOW_STATS=1 "$WINE_DIR/bin/wine" "$exe" "$impl"
            smoke_check "d3d12.exe for $arch started again" 120 "$log"
            if ! disk_cache_stats "$log" some none; then
                echo "Error: d3d12.exe for $arch started again did not get every shader from the disk cache"
                cat "$log"
                smoke_stop
                exit 1
            fi
            echo "    KosmicKrisp: a second process gets every shader from the disk cache"
        fi
    done
}

# check_d3d12_absent <impl> <arch> <exe> <env-command>...: run the d3d12.exe
# <exe> for <arch> with dxgi=<impl>, which has no d3d12.dll for that
# arch, and exit unless it found DXMT's adapter and then failed to load
# d3d12.dll with 126 (ERROR_MOD_NOT_FOUND), exiting with 5: the default
# dir has no d3d12.dll for that arch, and no other tree's D3D12 may load.
check_d3d12_absent() {
    local impl="$1" arch="$2" exe="$3" log
    shift 3
    echo "  Running d3d12.exe for $arch on $impl, which has no D3D12 for it..."
    log="$TMP_DIR/d3d12-$arch-$impl.log"
    run_limited 30 "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: d3d12.exe for $arch on $impl did not exit within 30 seconds"
    elif [ "$RUN_STATUS" -ne 5 ] ||
         ! grep -q "wine-build smoke test: $arch cannot load d3d12.dll, error 126[^0-9]*\$" "$log" ||
         ! grep -q "$DXGI_WANT" "$log"; then
        echo "Error: d3d12.exe for $arch on $impl did not fail to load d3d12.dll with 126 (status $RUN_STATUS)"
    elif grep -q "vkd3d-proton:" "$log"; then
        echo "Error: d3d12.exe for $arch on $impl loaded vkd3d-proton"
    else
        check_rules_read "d3d12.exe for $arch on $impl" "$log"
        check_freetype "d3d12.exe for $arch on $impl" "$log"
        grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
        return 0
    fi
    cat "$log"
    smoke_stop
    exit 1
}

# check_d3d12_mullion_no_metal4 <arch> <exe> <env-command>...: run the
# d3d12.exe <exe> for <arch> with dxgi=dxmt-mullion on a Mac without a Metal 4
# GPU, where Mullion's D3D12 still has a Metal device, with +loaddll in the
# env-command's WINEDEBUG, and exit unless, within 120 seconds, the log has
# the compatdb line of that rule (DXGI_WANT), shows Mullion's D3D12
# (mullion_d3d12_log_problems) and has no line of vkd3d-proton's, and the
# run either passes every step (status 0, "d3d12 works on") or stops at its
# first device (status 6) with the HRESULT D3D12CreateDevice returned.
# Which of the two it does depends on the GPU's Metal families, so the line
# printed says which, with METAL_DEVICES, for the record.
check_d3d12_mullion_no_metal4() {
    local arch="$1" exe="$2" log result=
    shift 2
    echo "  Running d3d12.exe for $arch on dxmt-mullion without a Metal 4 GPU..."
    log="$TMP_DIR/d3d12-$arch-dxmt-mullion.log"
    run_limited 120 "$log" "$@" "$WINE_DIR/bin/wine" "$exe" dxmt-mullion
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: d3d12.exe for $arch on dxmt-mullion did not exit within 120 seconds"
    elif ! grep -q "$DXGI_WANT" "$log"; then
        echo "Error: d3d12.exe for $arch on dxmt-mullion did not print '$DXGI_WANT'"
    elif ! mullion_d3d12_log_problems "$log" > "$log.problems"; then
        echo "Error: the log of d3d12.exe for $arch on dxmt-mullion does not show Mullion's D3D12:"
        sed 's/^/  /' "$log.problems"
    elif grep -q "vkd3d-proton:" "$log"; then
        echo "Error: d3d12.exe for $arch on dxmt-mullion ran on vkd3d-proton"
    elif [ "$RUN_STATUS" -eq 0 ] && grep -q "wine-build smoke test: $arch d3d12 works on " "$log"; then
        result="Mullion's D3D12 runs every step on $METAL_DEVICES."
    elif [ "$RUN_STATUS" -eq 6 ] &&
         grep -q "wine-build smoke test: $arch D3D12CreateDevice on the dxgi adapter failed, 0x" "$log"; then
        result="Mullion's D3D12 has no device on $METAL_DEVICES:"
    else
        echo "Error: d3d12.exe for $arch on dxmt-mullion without a Metal 4 GPU neither passed nor"
        echo "stopped at its first device (status $RUN_STATUS)"
    fi
    if [ -z "$result" ]; then
        cat "$log"
        smoke_stop
        exit 1
    fi
    echo "    $result"
    check_rules_read "d3d12.exe for $arch on dxmt-mullion" "$log"
    check_freetype "d3d12.exe for $arch on dxmt-mullion" "$log"
    grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
}

# check_d3d12_no_gpu <arch> <exe> <env-command>...: run the d3d12.exe <exe>
# for <arch> as check_d3d12_runs does, on a Mac without a Metal 4 GPU, with
# the Vulkan loader's errors, warnings and driver search in the log, and exit
# unless it exited with 6 after D3D12CreateDevice on DXMT's adapter returned
# E_FAIL (0x80004005), which is what vkd3d-proton makes of the instance the
# Vulkan loader cannot create, and the loader read the bundled manifest and
# found no GPU, as for vulkan.exe (vulkan_no_gpu). That still shows that
# d3d12.dll, d3d12core.dll, DXMT's dxgi.dll, winevulkan and the loader load.
check_d3d12_no_gpu() {
    local arch="$1" exe="$2" log want
    shift 2
    echo "  Running d3d12.exe for $arch, which must find DXMT's adapter and no Vulkan device..."
    log="$TMP_DIR/d3d12-$arch.log"
    run_limited 120 "$log" "$@" VK_LOADER_DEBUG=error,warn,driver "$WINE_DIR/bin/wine" "$exe"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: d3d12.exe for $arch did not exit within 120 seconds"
    elif [ "$RUN_STATUS" -eq 0 ]; then
        echo "Error: d3d12.exe for $arch created a D3D12 device, though smoke/metal4.m found no Metal 4 GPU"
    elif [ "$RUN_STATUS" -ne 6 ]; then
        echo "Error: d3d12.exe for $arch failed (status $RUN_STATUS) before or after its first device"
    else
        for want in "wine-build smoke test: $arch D3D12CreateDevice on the dxgi adapter failed, 0x80004005[^0-9a-f]*\$" \
                    "Found ICD manifest file .*/share/vulkan/icd\.d/kosmickrisp_mesa_icd\.aarch64\.json" \
                    "Failed to detect any valid GPUs"; do
            if ! grep "$want" "$log" >/dev/null; then
                echo "Error: d3d12.exe for $arch failed its first device, but did not print '$want'"
                cat "$log"
                smoke_stop
                exit 1
            fi
        done
        check_freetype "d3d12.exe for $arch" "$log"
        grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
        echo "    vkd3d-proton found DXMT's adapter, and the Vulkan loader no GPU."
        return 0
    fi
    cat "$log"
    smoke_stop
    exit 1
}

# check_d3dboth_runs <impl> <env-command>...: build smoke/d3dboth.c for x86_64
# and aarch64 and run it in the booted throwaway prefix with dxgi=<impl>
# (dxgi_rule), once with D3D11 loaded first and once with D3D12, and exit
# unless each run compiles and runs compute shaders of both APIs in turn, from
# empty shader caches, then presents frames of both, each to a window of its
# own, and reads the colors back. With dxmt-mullion the two come from two
# trees, and the log must show both bridges loaded, DXMT's winemetal.dll and
# Mullion's mullionmetal.dll. Without a Metal 4 GPU (METAL4=0, see
# metal4_probe) the programs are only built. A clean run takes about 2
# seconds.
check_d3dboth_runs() {
    local impl="$1" arch exe log first want wants cache
    shift
    for arch in x86_64 aarch64; do
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$TMP_DIR/d3dboth-$arch.exe" \
            "$REPO_DIR/smoke/d3dboth.c"
    done
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the d3dboth.exe runs with $impl: they need a Metal 4 GPU."
        return 0
    fi
    for arch in x86_64 aarch64; do
        exe="$TMP_DIR/d3dboth-$arch.exe"
        dxgi_rule "$impl" "$(basename "$exe")"
        time_mark "smoke: d3dboth.exe $arch with $impl"
        for first in 11 12; do
            echo "  Running d3dboth.exe for $arch with $impl, D3D$first first..."
            log="$TMP_DIR/d3dboth-$arch-$impl-$first.log"
            cache="$TMP_DIR/d3dboth-$arch-$impl-$first.cache"
            mkdir -p "$cache/dxmt" "$cache/mullion"
            run_limited 30 "$log" "$@" "${DXGI_RULE[@]}" WINEDEBUG=-all,+loaddll \
                DXMT_SHADER_CACHE_PATH="$cache/dxmt" MULLION_SHADER_CACHE_PATH="$cache/mullion" \
                VKD3D_SHADER_CACHE_PATH="$cache" MESA_SHADER_CACHE_DIR="$cache" \
                "$WINE_DIR/bin/wine" "$exe" "$first"
            smoke_check "d3dboth.exe for $arch with $impl, D3D$first first" 30 "$log"
            check_rules_read "d3dboth.exe for $arch with $impl, D3D$first first" "$log"
            wants=("wine-build smoke test: $arch the compute shaders of both ran, D3D$first first"
                   "wine-build smoke test: $arch presented D3D11 and D3D12 frames in one process, D3D$first first"
                   "$DXGI_WANT" "trace:loaddll:.* Loaded L\".*winemetal\\.dll\" at ")
            if [ "$impl" = dxmt-mullion ]; then
                wants+=("trace:loaddll:.* Loaded L\".*mullionmetal\\.dll\" at ")
            fi
            for want in "${wants[@]}"; do
                if ! grep -q "$want" "$log"; then
                    echo "Error: d3dboth.exe for $arch with $impl, D3D$first first, did not print '$want'"
                    cat "$log"
                    smoke_stop
                    exit 1
                fi
            done
            grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
        done
    done
}

# check_streamout_runs <env-command>...: build smoke/streamout.c for
# x86_64 and i686 and run it in the booted throwaway prefix on DXMT, and exit
# with the log unless each passes every case of its stream output, and DXMT
# logged no failed command buffer ("Device error") and no message of one
# ("Frame <n>: "). The runs have Metal shader validation on, which reports
# each load or store outside a buffer in such a message: the failure the
# bounds, unbind, no-target and pipeline-switch cases guard against, and in
# the first three one no readback sees, and what the functions that count a
# draw's output on the GPU (the indirect and geometry cases) must not do
# either; Metal's "Metal GPU Validation Enabled" line has to show that it
# was on. DXMT's shader cache is off, so that a shader variant an
# earlier build compiled and cached cannot stand in for the one under test.
# The program prints each case's name as it starts it, so the last of those
# is the case that hung or failed. A clean run takes about a second, so the
# limit of 10 seconds catches a hang and nothing else. On a Mac without a Metal 4
# GPU (METAL4=0, see metal4_probe), whose GPU is not of the Apple7 family
# either, DXMT takes its experimental path for other GPUs
# (dxmt_device.cpp). The cases are written for the Apple GPU path, so the
# programs are only built there.
check_streamout_runs() {
    local arch exe log last want
    for arch in x86_64 i686; do
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$TMP_DIR/streamout-$arch.exe" \
            "$REPO_DIR/smoke/streamout.c"
    done
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the stream output runs: the path for Apple GPUs needs one."
        return 0
    fi
    for arch in x86_64 i686; do
        exe="$TMP_DIR/streamout-$arch.exe"
        dxgi_rule "$DXGI_DEFAULT" "$(basename "$exe")"
        time_mark "smoke: streamout.exe $arch"
        echo "  Running streamout.exe for $arch with Metal shader validation..."
        log="$TMP_DIR/streamout-$arch.log"
        run_limited 10 "$log" "$@" "${DXGI_RULE[@]}" MTL_SHADER_VALIDATION=1 DXMT_SHADER_CACHE=0 \
            "$WINE_DIR/bin/wine" "$exe"
        last=$(grep "wine-build smoke test: $arch case " "$log" | tail -n 1 | tr -d '\r' | sed 's/.* case //')
        smoke_check "streamout.exe for $arch, in case '$last'," 10 "$log"
        for want in "wine-build smoke test: $arch stream output cases passed" "$DXGI_WANT" \
                    "Metal GPU Validation Enabled"; do
            if ! grep -q "$want" "$log"; then
                echo "Error: streamout.exe for $arch did not print '$want'"
                cat "$log"
                smoke_stop
                exit 1
            fi
        done
        if grep -Eq "err: +(Device error|Frame [0-9]+: )" "$log"; then
            echo "Error: Metal shader validation or the GPU reported an error for streamout.exe for $arch;"
            echo "the case named before the first 'err:' line about a frame caused it:"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "wine-build smoke test: $arch stream output" "$log" | sed 's/^/    /'
    done
}

# check_dxmt_runs <env-command>...: build smoke/dxmt.c for x86_64, i686 and
# aarch64 and run each of its cases in the booted throwaway prefix on DXMT, and
# exit unless every case passes: DXMT's CreateInputLayout and
# CreateGeometryShaderWithStreamOutput refuse bytecode whose header states more
# than the length passed and CreatePixelShader a shader that reads
# SV_InnerCoverage (bytecode), SwapDeviceContextState keeps the installed
# state it swaps in again (swap-state), a deferred context released after its
# device keeps the device until it is destroyed itself (deferred), draws on a
# D24 target get Direct3D's constant depth bias with and without a pixel shader
# and through a geometry shader (depth-bias), and a draw through a geometry
# shader or tessellation in the render pass of another one with the other index
# format, or the other of indexed and non-indexed, gets a pipeline of its own
# (geometry-index, tessellation-index), and a device released right after a
# draw, while DXMT still compiles and encodes it, is destroyed without a crash
# or a hang (release-after-draw), a geometry shader that passes its triangles
# through is taken as a pass-through, which DXMT draws behind tessellation, and
# no shader that differs from one is (pass-through), and a swap chain released
# in a DLL's detach at process exit, the DLL smoke/dxmthold.c built beside the
# program, is destroyed and the process ends (swap-chain-detach), a DXGI
# factory answers IDXGIFactory7 (factory7), a cube texture whose layer count is
# no multiple of 6 keeps all its layers (cube-layers), an occlusion query that
# ends without a draw completes, as do those that a command list leaves open
# (query-end), and a buffer takes typed views in
# the formats CheckFormatSupport reports and reads the right elements through
# them (typed-buffers), and depth and stencil survive copies from and to
# staging textures (depth-copy), and a Flush returns only once the GPU has
# written what the device wrote to a texture it shares with another one, and at
# once without such a write (shared-flush), and it waits again once the fence
# of a Wait is signaled, not for work submitted after the write, and without
# keeping other threads from the context (flush-wait), textures keep their
# initial data however many are created before a flush (initial-data), a
# texture bound as an output leaves its shader resource slots (view-hazard), a
# dynamic buffer that a command list maps too keeps what each copy was to read
# (list-discard), texture descriptions that Metal would abort on get an error
# (textures), a render pass takes more scissor rectangles than Metal's driver
# keeps (scissors), a fence sets the event it was given, at once for a value it
# has (fence-events), a draw without a pixel shader writes its depth after one
# without a depth test (depth-toggle), an atomic past the end of a view changes
# nothing (atomic-bounds), a buffer of which a shader uses only the counter or
# the size works (uav-usage), textures take their initial data at any pitch
# (data-pitch), updates and copies of staging textures work, also between
# compressed and uncompressed ones (staging-copies), copies to and from the
# sRGB twin of a format keep the bytes (srgb-copies), the output has its modes
# for 16-bit float buffers too (display-modes), a refused ResizeBuffers leaves
# the swap chain as it was (failed-resize), one is refused while the program
# holds a back buffer and only then (held-buffer), a swap chain refuses a frame
# latency it cannot have (frame-latency), WaitForVBlank waits for refreshes
# (vertical-blank), an output a pixel shader does not write is 0
# (unset-outputs), derivatives of inputs are right in a quad some pixels of
# which have returned (quad-derivatives) and so are the LODs of samples
# (quad-samples), a LOD halfway between two mips reads the upper one
# (mip-rounding), the bias of a sampler applies to gradients and LOD queries
# (sampler-bias), inputs that share a register are evaluated apart
# (packed-inputs), a centroid of a pixel covered in part or whole is at a
# sample of the sample mask (masked-centroid), a write to a slot without a view
# changes no buffer (unbound-uavs), a pixel shader writes for the samples of
# the sample mask and a query counts forced samples (sample-counts), shaders
# read no mip that SetResourceMinLOD takes off (resource-clamp), a pixel shader
# with forced early tests keeps its stores on a multisampled target
# (early-stores), ClearUnorderedAccessViewUint writes the bits it is given in
# every format (uint-clears), ClearView clears the rectangles it is given, or
# all, of an unordered access view (clear-view), a LOD clamp of a texture or of
# the shader above a sampler's MaxLOD wins (clamp-above-max), a texture of one
# channel reads 0, 0 and 1 beside its red, also if the shader compares it
# (compared-color), and 0 in all without a view or a mip (compared-nothing), an
# element of a UAV keeps the store of the last draw (uav-order), draws that
# build lists of fragments share a render pass (pass-sharing), a pixel shader
# that waits for a lock writes nothing behind a discard and gets the lock
# (discard-lock), targets of 8 samples keep the right ones when they are
# resolved behind a pass that loads them (resolve-samples), a resolve comes
# after a draw that reads the texture it writes (resolve-read) and after a
# clear of it (resolve-clear), a draw samples read-only depth and stencil as
# cleared (readonly-clear) and a texture from before the next draw writes it
# (sampled-store), SV_Position is that of the sample (sample-position), and a
# resolve averages in the format it names (resolve-format); smoke/dxmt.c says
# how.
# Each case is a process of its own, so a case that crashes cannot hide the
# result of another, and each has to get DXMT's tree from compatdb.so, since
# Wine's own d3d11 passes them too. DXMT's shader cache is off, so that a
# shader variant an earlier build compiled and cached, such as the depth bias
# of a converted pixel shader, cannot stand in for the one under test. Each but
# packed-inputs, resource-clamp and compared-nothing runs again with Metal's
# API and shader validation. The API validation aborts the program on a call
# Metal does not allow, such as a view in another pixel format of a texture
# made without the usage for it, which can work without it. Shader validation
# is on as in check_streamout_runs: a load outside a buffer, such as patches
# whose indices are read at the other width, need not change the pixels a case
# reads back. DXMT logs each such report of the validation as a failed frame
# ("Frame <n>: "), which fails the check, and Metal's "Metal GPU Validation
# Enabled" and "Metal API Validation Enabled" lines have to show that both were
# on. On a Mac without a Metal 4 GPU (METAL4=0, see metal4_probe) DXMT takes
# its experimental path for other GPUs (dxmt_device.cpp), which the check is
# not for, so the programs are only built there. A clean run of a case takes
# about 0.5 seconds with validation as without. On an M5 Max shared-flush takes
# about 0.5 seconds without and 2.5 with validation, flush-wait 0.3 to 0.4 and
# 0.85. resolve-samples draws for up to 2.5 seconds in both. The limits of 5
# and 10 seconds leave room for a loaded machine and for winedbg's backtrace of
# a case that crashes.
check_dxmt_runs() {
    local arch exe log name cases
    cases=(bytecode swap-state deferred depth-bias geometry-index tessellation-index
           release-after-draw pass-through swap-chain-detach factory7 cube-layers query-end
           typed-buffers depth-copy shared-flush flush-wait initial-data view-hazard
           list-discard textures scissors fence-events depth-toggle atomic-bounds uav-usage
           data-pitch staging-copies srgb-copies display-modes failed-resize held-buffer
           frame-latency vertical-blank unset-outputs quad-derivatives quad-samples mip-rounding sampler-bias
           packed-inputs masked-centroid unbound-uavs sample-counts resource-clamp
           early-stores uint-clears clear-view clamp-above-max compared-color compared-nothing
           uav-order pass-sharing discard-lock resolve-samples resolve-read resolve-clear readonly-clear
           sampled-store sample-position resolve-format)
    for arch in x86_64 i686 aarch64; do
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$TMP_DIR/dxmt-$arch.exe" \
            "$REPO_DIR/smoke/dxmt.c" -ld3d11 -ldxgi
        # Beside the program, where its swap-chain-detach case loads it
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -shared -o "$TMP_DIR/dxmthold-$arch.dll" \
            "$REPO_DIR/smoke/dxmthold.c"
    done
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the dxmt.exe runs: the path for Apple GPUs needs one."
        return 0
    fi
    for arch in x86_64 i686 aarch64; do
        exe="$TMP_DIR/dxmt-$arch.exe"
        dxgi_rule "$DXGI_DEFAULT" "$(basename "$exe")"
        time_mark "smoke: dxmt.exe $arch"
        for name in "${cases[@]}"; do
            log="$TMP_DIR/dxmt-$arch-$name.log"
            echo "  Running dxmt.exe $name for $arch..."
            run_limited 5 "$log" "$@" "${DXGI_RULE[@]}" DXMT_SHADER_CACHE=0 "$WINE_DIR/bin/wine" "$exe" "$name"
            smoke_check "dxmt.exe $name for $arch" 5 "$log"
            check_dxmt_log "$arch" "$name" "$log"
            grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
            # Its vertex outputs have two components each, and the validation
            # reports the two that they leave undefined
            [ "$name" != packed-inputs ] || continue
            # No view, or one whose mips are all clamped off, reads through a
            # null texture, which the validation reports
            case "$name" in resource-clamp|compared-nothing) continue ;; esac
            log="$TMP_DIR/dxmt-$arch-$name-validation.log"
            echo "  Running dxmt.exe $name for $arch with Metal's validation..."
            run_limited 10 "$log" "$@" "${DXGI_RULE[@]}" MTL_DEBUG_LAYER=1 MTL_SHADER_VALIDATION=1 DXMT_SHADER_CACHE=0 \
                "$WINE_DIR/bin/wine" "$exe" "$name"
            # Before the status: a case whose readback also failed exits 1
            if grep -Eq "err: +(Device error|Frame [0-9]+: )" "$log"; then
                echo "Error: Metal shader validation or the GPU reported an error for dxmt.exe $name for $arch:"
                cat "$log"
                smoke_stop
                exit 1
            fi
            smoke_check "dxmt.exe $name for $arch with Metal's validation" 10 "$log"
            check_dxmt_log "$arch" "$name" "$log" "Metal GPU Validation Enabled" \
                "Metal API Validation Enabled"
        done
    done
}

# check_nvext_runs <impl> <env-command>...: build smoke/nvext.c for x86_64
# and aarch64 and run it in the booted throwaway prefix three times with
# dxgi=<impl> (dxgi_rule), and exit unless each run reads its rule
# without a warning and finds what smoke/nvext.c expects: first with a
# WINE_COMPATDB rule that sets nvext, which must turn DXMT's NVIDIA
# extensions on (NVIDIA's vendor ID, the NGXCore registry value, nvngx.dll
# loading from it with its NGX entry points, nvapi64.dll loading and
# NvAPI_Initialize succeeding, and on a Mac with a Metal 4 GPU NGX
# initialising with a D3D11 device and DLSS upscaling two colors to the right
# picture, and with dxmt-mullion, whose nvngx.dll has D3D12 entry points too,
# both with a D3D12 device as well), then without, which must leave them off:
# Apple's vendor ID and both DLLs failing to load, with the registry value the
# first run wrote left in place for games that have them. With the default value
# that second run is what every program gets. The third run sets
# nvext=false with DXMT_ENABLE_NVEXT=1 exported, which the rule must remove
# to leave the extensions off. Each run also checks that WinVerifyTrust
# accepts the signature Step 4e gave the nvngx.dll placeholder in system32,
# which needs the prefix to trust the bundle's certificate, and rejects a
# copy without it or with a changed byte, and the copy Step 4e signed with a
# key whose certificate the prefix does not trust (CERT_E_UNTRUSTEDROOT),
# and that Wine takes the lists Step 4d shipped: the Disallowed store holds
# the disallowed list, and a chain to a root of the root list adds that
# root. Wine ignores a list it cannot verify, so this fails a bundle whose
# lists would not work. The DLLs are 64-bit only, so there is no i686 run.
# A clean run takes about a second.
check_nvext_runs() {
    local impl="$1" arch exe log run mode label exported want wants apis=()
    shift
    cp "$TMP_DIR/nvngx-untrusted.dll" "$TMP_DIR/prefix/drive_c/nvngx-untrusted.dll"
    # Without a Metal 4 GPU a device may not be there to hand to NGX.
    if [ "$METAL4" -eq 1 ]; then
        case "$impl" in
            dxmt-mullion) apis=("d3d11,d3d12") ;;
            *) apis=(d3d11) ;;
        esac
    fi
    for arch in x86_64 aarch64; do
        exe="$TMP_DIR/nvext-$arch.exe"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/nvext.c" \
            -ldxgi -ld3d11 -ladvapi32 -lwintrust -lcrypt32
        time_mark "smoke: nvext.exe $arch on $impl"
        for run in on off false; do
            mode=off
            label="nvext.exe off for $arch on $impl"
            log="$TMP_DIR/nvext-$arch-$impl-$run.log"
            exported=()
            case "$run" in
                on)
                    mode=on
                    label="nvext.exe on for $arch on $impl"
                    dxgi_rule "$impl" "$(basename "$exe")" ";nvext=true"
                    wants=("compatdb: .*nvext = true, WINE_COMPATDB line 1")
                    ;;
                off)
                    dxgi_rule "$impl" "$(basename "$exe")"
                    wants=("compatdb: .*nvext = unset (upstream")
                    ;;
                false)
                    label+=" (nvext=false, DXMT_ENABLE_NVEXT=1 exported)"
                    dxgi_rule "$impl" "$(basename "$exe")" ";nvext=false"
                    exported=(DXMT_ENABLE_NVEXT=1)
                    wants=("compatdb: .*nvext = false, WINE_COMPATDB line 1\$"
                           "compatdb: .*env DXMT_ENABLE_NVEXT=, WINE_COMPATDB line 1: removed\$")
                    ;;
            esac
            echo "  Running $label..."
            run_limited 30 "$log" "$@" "${DXGI_RULE[@]}" "${exported[@]}" "$WINE_DIR/bin/wine" "$exe" \
                "$mode" 'C:\nvngx-untrusted.dll' "${apis[@]}"
            smoke_check "$label" 30 "$log"
            check_rules_read "$label" "$log"
            for want in "wine-build smoke test: $arch nvext $mode ok" "$DXGI_WANT" "${wants[@]}"; do
                if ! tr -d '\r' <"$log" | grep -q "$want"; then
                    echo "Error: $label did not print '$want'"
                    cat "$log"
                    smoke_stop
                    exit 1
                fi
            done
            grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
        done
    done
}

# check_nvdriver_runs <env-command>...: build smoke/nvdriver.c for
# x86_64 and run it twice on DXMT, each in a new
# session of the booted throwaway prefix, and exit unless each run gets that
# tree and reads the display adapters' DriverVersion and ProviderName that
# smoke/nvdriver.c expects: Wine's once the session's desktop started, then,
# with a WINE_COMPATDB rule that sets nvext, NVIDIA's after the program loads
# dxgi.dll, which DXMT's dxgi.dll writes, and after a display mode reset
# rebuilds the display devices, which win32u writes from the value
# compatdb.so hands to ntdll; without nvext, Wine's after both. A game
# rebuilds them on its activation and display mode changes, which is why the
# value has to reach win32u. The values come from
# the unix side and from code dxgi.dll's two halves share, so the x86_64 run
# that games take covers them. The new sessions keep the values of the run
# before out of each one. A run with nvext took up to 5.5 seconds on a
# current Mac, its session start and display device rebuild included. The
# display mode checks take about twice as long on a hosted runner, so the
# limit of a run is 33 seconds, about 3 times that.
check_nvdriver_runs() {
    local exe="$TMP_DIR/nvdriver-x86_64.exe" log mode want
    if [ ! -f "$exe" ]; then
        "$MINGW_DIR/bin/x86_64-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/nvdriver.c" \
            -ladvapi32 -luser32
        time_mark "smoke: nvdriver.exe"
    fi
    for mode in on off; do
        log="$TMP_DIR/nvdriver-$mode.log"
        echo "  Running nvdriver.exe $mode for x86_64 in a new session..."
        if [ "$mode" = on ]; then
            dxgi_rule "$DXGI_DEFAULT" "$(basename "$exe")" ";nvext=true"
            want="compatdb:   nvext = true, WINE_COMPATDB line 1"
        else
            dxgi_rule "$DXGI_DEFAULT" "$(basename "$exe")"
            want="compatdb:   nvext = unset (upstream"
        fi
        smoke_stop
        run_limited 33 "$log" "$@" "${DXGI_RULE[@]}" "$WINE_DIR/bin/wine" "$exe" "$mode"
        smoke_check "nvdriver.exe $mode" 33 "$log"
        for want in "wine-build smoke test: x86_64 nvdriver $mode ok" "$DXGI_WANT" "$want"; do
            if ! tr -d '\r' <"$log" | grep -q "$want"; then
                echo "Error: nvdriver.exe $mode did not print '$want'"
                cat "$log"
                smoke_stop
                exit 1
            fi
        done
        grep "wine-build smoke test: x86_64 " "$log" | sed 's/^/    /'
    done
}

# check_dxmt_log <arch> <case> <log> [<line>...]: exit with the log
# unless the dxmt.exe run of <case> for <arch> in <log> passed on DXMT
# (DXGI_WANT, which the last dxgi_rule set) and printed each <line>.
check_dxmt_log() {
    local arch="$1" name="$2" log="$3" want
    shift 3
    for want in "wine-build smoke test: $arch $name check ok" "$DXGI_WANT" "$@"; do
        if ! grep -q "$want" "$log"; then
            echo "Error: dxmt.exe $name for $arch did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
    done
}

# check_storeorder_runs <env-command>...: build smoke/storeorder.c for
# x86_64, i686 and aarch64 and run it in the booted throwaway prefix on
# DXMT, and exit unless the last store or atomic of each thread to a texel
# stays: Metal can keep an earlier store of the same thread unless a texture
# fence follows it, which DXMT's shader converter adds. After an atomic it
# makes the store an atomic one, or puts a fence over device memory before
# it, and before a read after an atomic it puts that fence too. Without the
# texture fence the GPU loses about a third of the texels of a store
# before an atomic, so one run finds a DXMT without any. Between two stores
# it loses some 40 to 200 texels in a million, in some shaders none that a run
# has shown, and in a typed buffer some in few runs. So the aarch64 program
# also has DXMT convert the shaders to Metal libraries, and metal-objdump,
# from the Metal toolchain build-dxmt.sh needs too, counts the stores and the
# fences in them: a fence after each store that a later one of the same thread
# can hit with another value, and none where no other can, since a fence costs
# several times the store. A loop of stores in a vertex, hull or domain shader
# gets one where it ends: one in each turn can make the shader run so long
# that Metal stops it. The shader cache is off, as in check_dxmt_runs. On a
# Mac without a Metal 4 GPU the program only converts, as dxmt.exe does not
# run there either. A clean run takes about a second; the limit of 10 seconds
# leaves room for a loaded machine.
check_storeorder_runs() {
    local arch exe log case name stores atomic_stores fences memory_fences want got
    local dir="$TMP_DIR/storeorder"
    mkdir -p "$dir"
    for arch in x86_64 i686 aarch64; do
        exe="$dir/storeorder-$arch.exe"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/storeorder.c" -ld3d11
        dxgi_rule "$DXGI_DEFAULT" "$(basename "$exe")"
        [ "$METAL4" -eq 1 ] || continue
        time_mark "smoke: storeorder.exe $arch"
        echo "  Running storeorder.exe for $arch..."
        log="$TMP_DIR/storeorder-$arch.log"
        run_limited 10 "$log" "$@" "${DXGI_RULE[@]}" DXMT_SHADER_CACHE=0 "$WINE_DIR/bin/wine" "$exe" run
        smoke_check "storeorder.exe for $arch" 10 "$log"
        check_storeorder_log "$arch" "store order check ok" "$log"
        grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
    done
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping storeorder.exe's shaders on the GPU: the path for Apple GPUs needs one."
    fi
    echo "  Counting the texture fences in the shaders DXMT converts for storeorder.exe..."
    log="$TMP_DIR/storeorder-convert.log"
    # The program writes the libraries to its working directory.
    run_limited 10 "$log" env -C "$dir" "$@" "${DXGI_RULE[@]}" "$WINE_DIR/bin/wine" "$exe" convert
    smoke_check "storeorder.exe convert" 10 "$log"
    check_storeorder_log aarch64 "store order shaders converted" "$log"
    # <case> <stores> <atomic stores> <texture fences> <memory fences>. The
    # memory fence of atomic-chain is for the second store: Metal does not order
    # a store after an atomic one either. domain-loops has one texture fence more
    # than the other stages, after its last store: DXMT runs a domain shader for
    # several vertices in one thread, and the next one's stores follow.
    for case in "store-atomic 0 1 0 0" "loops 2 0 1 0" "after-loop 2 0 2 0" "apart 2 0 0 0" "once 1 0 0 0" \
        "atomic-store 0 1 0 0" "atomic-branch 1 0 0 1" "atomic-chain 1 1 0 1" "atomic-read 0 0 1 1" "clear 1 0 0 0" \
        "turns 1 0 0 0" "turns-meet 1 0 1 0" "buffer 2 0 1 0" "buffer-apart 2 0 0 0" \
        "vertex 0 1 0 0" "vertex-loops 4 0 3 0" "domain 0 1 0 0" "hull-loops 4 0 3 0" "domain-loops 4 0 4 0"; do
        read -r name stores atomic_stores fences memory_fences <<< "$case"
        want="$stores stores, $atomic_stores atomic stores, $fences texture fences, $memory_fences memory fences"
        log="$dir/$name.txt"
        if ! xcrun metal-objdump --disassemble "$dir/$name.metallib" > "$log" 2>&1; then
            echo "Error: metal-objdump cannot read the shader DXMT converted for $name:"
            cat "$log"
            smoke_stop
            exit 1
        fi
        got="$(grep -c 'call .*@air\.write_texture' "$log" || true) stores"
        got="$got, $(grep -c 'call .*@air\.atomic_store' "$log" || true) atomic stores"
        got="$got, $(grep -c 'call .*@air\.fence_texture' "$log" || true) texture fences"
        got="$got, $(grep -c 'call .*@air\.atomic\.fence' "$log" || true) memory fences"
        if [ "$got" != "$want" ]; then
            echo "Error: the shader DXMT converted for $name has $got, not $want:"
            cat "$log"
            smoke_stop
            exit 1
        fi
        echo "    $name: $got"
    done
}

# check_storeorder_log <arch> <want> <log>: exit with the log unless
# storeorder.exe printed <want> and got the tree of dxgi_rule.
check_storeorder_log() {
    local want
    for want in "wine-build smoke test: $1 $2" "$DXGI_WANT"; do
        if ! grep -q "$want" "$3"; then
            echo "Error: storeorder.exe for $1 did not print '$want'"
            cat "$3"
            smoke_stop
            exit 1
        fi
    done
}

# check_otherwindow_runs <env-command>...: build smoke/otherwindow.c
# for x86_64 and i686 and run it in the booted throwaway prefix, its three
# processes on DXMT, and exit unless its third
# process created Direct3D 11 swap chains on the windows of the other two,
# and a Vulkan surface on the child window one of them made in the toplevel
# of the other, as the GPU processes of Chromium-based programs do;
# smoke/otherwindow.c says how. On a Mac without a Metal 4 GPU (METAL4=0,
# see metal4_probe) DXMT and KosmicKrisp have no device for it, so
# these runs are left out there. A clean run takes about 3 seconds, three
# Wine processes; the limit of 30 seconds leaves room for a loaded machine.
# Before those runs, each arch runs the program's gdi case
# (run_otherwindow_gdi), which needs no GPU and runs once more with an x86_64
# process and an i686 one, and its opengl case (run_otherwindow_opengl), on
# Zink with the built-in rules when the Mac has Zink (ZINK_GL), and on Apple's
# OpenGL with an opengl=cgl rule when it has an accelerated renderer
# (ACCEL_GL); the step says which runs it leaves out. The x86_64 program runs
# its parent case (run_otherwindow_parent) with Direct3D 11 on DXMT, and with
# OpenGL on Zink; Apple's OpenGL shows such a window without a hosted layer,
# which is what the case is about. Which code winemac runs for it does not
# depend on the arch.
check_otherwindow_runs() {
    local arch exe log want
    for arch in x86_64 i686; do
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$TMP_DIR/otherwindow-$arch.exe" \
            "$REPO_DIR/smoke/otherwindow.c" -ld3d11 -ldxgi -ldxguid -lopengl32 -lgdi32
    done
    xcrun clang -O2 -framework CoreFoundation -framework CoreGraphics -framework ImageIO \
        -o "$TMP_DIR/wincapture" "$REPO_DIR/smoke/wincapture.c"
    if [ "$ZINK_GL" -eq 0 ]; then
        echo "  Skipping the otherwindow.exe opengl runs on Zink: they need a Metal 4 GPU."
    fi
    if [ "$ACCEL_GL" -eq 0 ]; then
        echo "  Skipping the otherwindow.exe opengl runs on Apple's OpenGL: this Mac has no"
        echo "  accelerated renderer."
    fi
    for arch in x86_64 i686; do
        run_otherwindow_gdi "$arch" "$arch" "$@"
        if [ "$ZINK_GL" -eq 1 ]; then
            run_otherwindow_opengl "$arch" default zink "$@"
        fi
        if [ "$ACCEL_GL" -eq 1 ]; then
            run_otherwindow_opengl "$arch" cgl Apple "$@" WINE_COMPATDB="exe=otherwindow-$arch.exe;opengl=cgl"
        fi
    done
    run_otherwindow_gdi x86_64 i686 "$@"
    if [ "$ZINK_GL" -eq 1 ]; then
        run_otherwindow_parent opengl default "$@"
    fi
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the otherwindow.exe runs: DXMT and KosmicKrisp need a Metal 4 GPU."
        return 0
    fi
    for arch in x86_64 i686; do
        exe="$TMP_DIR/otherwindow-$arch.exe"
        log="$TMP_DIR/otherwindow-$arch.log"
        dxgi_rule "$DXGI_DEFAULT" "$(basename "$exe")"
        time_mark "smoke: otherwindow.exe $arch"
        echo "  Running otherwindow.exe for $arch..."
        run_limited 30 "$log" "$@" "${DXGI_RULE[@]}" "$WINE_DIR/bin/wine" "$exe"
        smoke_check "otherwindow.exe for $arch" 30 "$log"
        for want in "wine-build smoke test: $arch other window ok" "$DXGI_WANT"; do
            if ! grep -q "$want" "$log"; then
                echo "Error: otherwindow.exe for $arch did not print '$want'"
                cat "$log"
                smoke_stop
                exit 1
            fi
        done
        grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
    done
    run_otherwindow_parent d3d11 default "$@"
}

# check_clientview_runs <env-command>...: build smoke/clientview.c for aarch64
# and run its cases in the booted throwaway prefix through smoke/wincapture.c,
# which check_otherwindow_runs built. The program presents to a window and draws
# into it with GDI, and the capture has to show the one of the two pictures the
# case is about (check_window_halves): the frame while a swapchain is there, also
# when no other frame comes, with a GDI child window above it, and what GDI drew
# before the first frame, once the swapchain or the OpenGL context is gone, or
# with UpdateLayeredWindow. winemac used to hide the view of a Vulkan swapchain
# and of OpenGL at each GDI flush, so a blinking caret made the window flash
# (mach9 #714, #718). Vulkan runs every case, OpenGL its own on Zink and the ones
# about the context on Apple's OpenGL, and mtld3d, DXMT, vkd3d-proton and
# wined3d on Vulkan the two that a change for one of them can break in the
# others. On single-buffered OpenGL, DirectDraw and wined3d on OpenGL what GDI
# draws has to show at once, also while they still present. win32u tells wined3d
# from a program's own OpenGL by the pixel format of the DC, so one run gives
# the window that format before wined3d draws, which wined3d's trace has to
# confirm, and one brings a swapchain back to its window. The architecture does
# not matter: the code is on the unix side. Left out without a Metal 4 GPU. A
# clean run takes about 2 seconds; the limit of 20 leaves room for a loaded
# machine.
check_clientview_runs() {
    local exe="$TMP_DIR/clientview.exe" headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    local run name rule what log quit api case renderer format
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping clientview.exe: it needs a Metal 4 GPU."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/clientview.c; bin/build-mesa.sh installs them"
        smoke_stop
        exit 1
    fi
    "$MINGW_DIR/bin/aarch64-w64-mingw32-clang" -O2 -I "$headers" -o "$exe" "$REPO_DIR/smoke/clientview.c" \
        -ld3d9 -ld3d11 -ldxgi -lgdi32 -lopengl32
    for run in "vulkan idle" "vulkan replaced" "vulkan reopened" "vulkan child" "vulkan first" "vulkan destroyed" \
               "vulkan again" "vulkan retired" "vulkan covered" "vulkan device" "vulkan surface" "vulkan layered" \
               "d3d9 idle" "d3d9 destroyed" "d3d11 idle" "d3d11 destroyed" "d3d12 idle" "d3d12 destroyed" \
               "d3d9 idle wined3d-vulkan" "d3d9 destroyed wined3d-vulkan" \
               "d3d9 over wined3d-gl" "d3d9 ownformat wined3d-gl" "d3d11 swapchain wined3d-gl" \
               "ddraw over" "ddraw returned" "glsingle over" "glsingle over cgl" \
               "opengl idle" "opengl released" "opengl child" "opengl first" "opengl thread" "opengl covered" \
               "opengl idle cgl" "opengl covered cgl"; do
        read -r api case name <<<"$run"
        rule=()
        case "$name" in
        wined3d-*) rule=(WINE_COMPATDB="exe=clientview.exe;d3d9=wined3d;dxgi=wined3d;wined3d=${name#wined3d-}") ;;
        cgl)
            if [ "$ACCEL_GL" -eq 0 ]; then
                echo "  Skipping clientview.exe $api $case (cgl): no accelerated Apple OpenGL renderer."
                continue
            fi
            rule=(WINE_COMPATDB="exe=clientview.exe;opengl=cgl") ;;
        esac
        if [ "$case" = ownformat ]; then rule+=(WINEDEBUG=-all,trace+d3d); fi
        what="clientview.exe $api $case${name:+ ($name)}"
        log="$TMP_DIR/clientview-$api-$case${name:+-$name}.log"
        quit="${log%.log}.quit"
        rm -f "$quit"
        time_mark "smoke: $what"
        echo "  Running $what..."
        run_limited 20 "$log" "$TMP_DIR/wincapture" "${log%.log}.png" "$quit" \
            "$@" "${rule[@]+"${rule[@]}"}" "$WINE_DIR/bin/wine" "$exe" "$api" "$case" "Z:${quit//\//\\}"
        smoke_check "$what" 20 "$log"
        if ! grep -q "wine-build smoke test: aarch64 clientview $api $case ok" "$log"; then
            echo "Error: $what did not print 'clientview $api $case ok'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        if [ "$case" = ownformat ]; then
            format=$(sed -n "s/.*clientview $api $case format \([0-9]*\).*/\1/p" "$log")
            if ! grep -q "Found iPixelFormat=${format:-none} for" "$log"; then
                echo "Error: $what gave the window format ${format:-none}, which is not the one wined3d chose:"
                grep "Found iPixelFormat=" "$log" || true
                smoke_stop
                exit 1
            fi
        fi
        if [ "$api" = opengl ] || [ "$api" = glsingle ]; then
            renderer=zink
            if [ "$name" = cgl ]; then renderer=Apple; fi
            if ! grep -q "clientview $api $case renderer $renderer" "$log"; then
                echo "Error: $what did not run on the renderer $renderer"
                cat "$log"
                smoke_stop
                exit 1
            fi
        fi
        check_window_halves "$what" "$log"
    done
}

# check_sharedres_runs <env-command>...: build smoke/sharedres.c for
# x86_64, i686 and aarch64 and run it in the booted throwaway prefix, both
# of its processes on DXMT, and exit unless the
# second process opened the two textures the first shared, one through a
# legacy shared handle and one through an inheritable NT handle, and each
# process read back what the other drew, under the textures' keyed mutexes,
# as the Rockstar Games Launcher's helper process hands its textures over;
# smoke/sharedres.c says how. Without a Metal 4 GPU (METAL4=0, see
# metal4_probe) the programs are only built, as for otherwindow.exe. A clean
# run takes a few seconds, two Wine processes; the limit of 60 seconds
# covers the program's own limits of 20 seconds per wait.
check_sharedres_runs() {
    local arch exe log want
    for arch in x86_64 i686 aarch64; do
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$TMP_DIR/sharedres-$arch.exe" \
            "$REPO_DIR/smoke/sharedres.c" -ld3d11 -ldxgi -ldxguid
    done
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the sharedres.exe runs: DXMT needs a Metal 4 GPU."
        return 0
    fi
    for arch in x86_64 i686 aarch64; do
        exe="$TMP_DIR/sharedres-$arch.exe"
        log="$TMP_DIR/sharedres-$arch.log"
        dxgi_rule "$DXGI_DEFAULT" "$(basename "$exe")"
        time_mark "smoke: sharedres.exe $arch"
        echo "  Running sharedres.exe for $arch..."
        run_limited 60 "$log" "$@" "${DXGI_RULE[@]}" "$WINE_DIR/bin/wine" "$exe"
        smoke_check "sharedres.exe for $arch" 60 "$log"
        for want in "wine-build smoke test: $arch shared resources ok" "$DXGI_WANT"; do
            if ! grep -q "$want" "$log"; then
                echo "Error: sharedres.exe for $arch did not print '$want'"
                cat "$log"
                smoke_stop
                exit 1
            fi
        done
        grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
    done
}

# run_otherwindow_opengl <arch> <name> <renderer> <env-command>...: run the
# opengl case of otherwindow.exe for <arch> under <env-command>, as the run
# <name>, through smoke/wincapture.c, which captures the program's toplevel
# while its second process draws green into its own child window there and
# a third process blue into another child, and exit unless the run ended
# cleanly, both drawers got a renderer containing <renderer>, compatdb handed
# over the built-in rule's opengl=egl (default) or the run's own opengl=cgl
# rule (cgl), and each child shows its own color in the capture, so a frame
# that lands in the wrong child fails too. Before winemac showed the
# views of such windows in the toplevel's process, both showed the
# toplevel's background with opengl=cgl. A capture needs the Screen
# Recording permission of the app that runs this step; without it, the
# colors are not checked, and the step says so. A clean run takes about 2
# seconds, three Wine processes and the capture; the limit of 30 seconds
# leaves room for a loaded machine, as for the other otherwindow.exe runs.
run_otherwindow_opengl() {
    local arch="$1" name="$2" renderer="$3" what log quit line want
    shift 3
    what="otherwindow.exe opengl for $arch ($name)"
    log="$TMP_DIR/otherwindow-opengl-$arch-$name.log"
    quit="$TMP_DIR/otherwindow-opengl-$arch-$name.quit"
    rm -f "$quit"
    time_mark "smoke: $what"
    echo "  Running $what..."
    run_limited 30 "$log" "$TMP_DIR/wincapture" "$TMP_DIR/otherwindow-opengl-$arch-$name.png" "$quit" \
        "$@" WINEDEBUG=-all,err+winediag "$WINE_DIR/bin/wine" "$TMP_DIR/otherwindow-$arch.exe" opengl \
        "Z:${quit//\//\\}"
    if [ "$name" = default ]; then
        check_egl_used "$what" "$log"
        line="compatdb: .*opengl = egl, built-in$"
    else
        check_rules_read "$what" "$log"
        line="compatdb: .*opengl = cgl, WINE_COMPATDB line 1$"
    fi
    smoke_check "$what" 30 "$log"
    for want in "$line" "wine-build smoke test: $arch other window opengl ok" \
                "wine-build smoke test: $arch opengl renderer for a child of another process's toplevel: .*$renderer" \
                "wine-build smoke test: $arch opengl renderer for a child of another process in a toplevel of a third: .*$renderer"; do
        if ! grep -q "$want" "$log"; then
            echo "Error: $what did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
    done
    check_window_halves "$what" "$log"
    grep -e "wine-build smoke test: $arch " -e "^wincapture: " "$log" | sed 's/^/    /'
}

# run_otherwindow_gdi <arch> <drawer-arch> <env-command>...: run the gdi case
# of otherwindow.exe for <arch> under <env-command>, in which a second
# process, of <drawer-arch>, draws green into the left half of the toplevel
# of the first, and blue into a child window of its own in the right half,
# with one BitBlt per frame, as Chromium's software compositor does. The
# first process checks each frame with GetPixel, and wincapture whether the
# last one shows on the screen (check_window_halves). It fails unless
# - a frame that is lost, as the first process handles no messages for a
#   second, has the toplevel asked to paint, and so does one drawn through a
#   DC from before a resize,
# - frames arrive after resizes, also during frames, and follow the child
#   when the first process moves the container it is in,
# - a GetDC waits once, not each time, for a window whose thread handles no
#   messages, and not at all for a toplevel with per-pixel alpha.
# Before win32u gave the second process the toplevel's surface, winemac
# dropped its drawing. A clean run takes about 5 seconds, two Wine processes,
# two waits of a second and the capture; the limit of 30 seconds leaves room
# for a loaded machine.
run_otherwindow_gdi() {
    local arch="$1" drawer="$2" what log quit png
    shift 2
    what="otherwindow.exe gdi for $arch, drawn from $drawer"
    log="$TMP_DIR/otherwindow-gdi-$arch-$drawer.log"
    quit="$TMP_DIR/otherwindow-gdi-$arch-$drawer.quit"
    png="$TMP_DIR/otherwindow-gdi-$arch-$drawer.png"
    drawer="$TMP_DIR/otherwindow-$drawer.exe"
    rm -f "$quit"
    time_mark "smoke: $what"
    echo "  Running $what..."
    run_limited 30 "$log" "$TMP_DIR/wincapture" "$png" "$quit" \
        "$@" "$WINE_DIR/bin/wine" "$TMP_DIR/otherwindow-$arch.exe" gdi "Z:${quit//\//\\}" "Z:${drawer//\//\\}"
    smoke_check "$what" 30 "$log"
    if ! grep -q "wine-build smoke test: $arch other window gdi ok" "$log"; then
        echo "Error: $what did not print 'other window gdi ok'"
        cat "$log"
        smoke_stop
        exit 1
    fi
    check_window_halves "$what" "$log"
    grep -e "wine-build smoke test: $arch " -e "^wincapture: " "$log" | sed 's/^/    /'
}

# run_otherwindow_parent <api> <name> <env-command>...: run the parent case of
# otherwindow.exe for x86_64 under <env-command>, as the run <name>, through
# smoke/wincapture.c. Two processes render with <api> (d3d11 or opengl), green
# into a popup of the first process and blue into a child window of their own
# in another one, and the first process makes both popups children of its
# toplevel with SetParent. Exit unless the run ended cleanly and the halves of
# the toplevel show the two colors (check_window_halves). winemac used to host
# the renderers' layers in the popups' Cocoa windows only, and both halves
# went blank with the move. A clean run takes about 3 seconds, three Wine
# processes and the capture; the limit of 30 seconds leaves room for a loaded
# machine.
run_otherwindow_parent() {
    local api="$1" name="$2" what log quit
    shift 2
    what="otherwindow.exe parent $api for x86_64 ($name)"
    log="$TMP_DIR/otherwindow-parent-$api-$name.log"
    quit="$TMP_DIR/otherwindow-parent-$api-$name.quit"
    rm -f "$quit"
    time_mark "smoke: $what"
    echo "  Running $what..."
    run_limited 30 "$log" "$TMP_DIR/wincapture" "$TMP_DIR/otherwindow-parent-$api-$name.png" "$quit" \
        "$@" "$WINE_DIR/bin/wine" "$TMP_DIR/otherwindow-x86_64.exe" parent "$api" "Z:${quit//\//\\}"
    smoke_check "$what" 30 "$log"
    if ! grep -q "wine-build smoke test: x86_64 other window parent ok" "$log"; then
        echo "Error: $what did not print 'other window parent ok'"
        cat "$log"
        smoke_stop
        exit 1
    fi
    check_window_halves "$what" "$log"
    grep -e "wine-build smoke test: x86_64 " -e "^wincapture: " "$log" | sed 's/^/    /'
}

# check_window_halves <what> <log>: exit unless the capture smoke/wincapture.c
# took of the toplevel in the run <what> shows green in the left half and
# blue in the right one. Without the Screen Recording permission there is no
# capture, and the step says so.
check_window_halves() {
    local what="$1" log="$2" line side color r g b own other1 other2
    if grep -qx "wincapture: no screen capture access" "$log"; then
        echo "    Not checked whether the window shows its colors: no Screen Recording"
        echo "    permission for the app that runs this step."
        return 0
    fi
    for side in left right; do
        line=$(grep "^wincapture: $side " "$log") || line=""
        read -r r g b <<<"${line#wincapture: $side }"
        # green and blue as GDI, Apple's OpenGL and Zink show them, which the
        # toplevel's background is not
        if [ "$side" = left ]; then
            color=green own=$g other1=$r other2=$b
        else
            color=blue own=$b other1=$r other2=$g
        fi
        if [ -z "$line" ] || [ "$own" -lt 200 ] || [ "$other1" -gt 160 ] || [ "$other2" -gt 160 ]; then
            echo "Error: $what: the $side half is not $color in the capture: ${line:-no color}"
            cat "$log"
            smoke_stop
            exit 1
        fi
    done
}

# check_egl_host: build smoke/egl.c for the host and run it on the bundle's
# lib/external/libEGL.1.dylib, outside Wine, with nothing in its environment
# but HOST_ENV, whose VK_DRIVER_FILES names the bundle's manifest directory, as
# ntdll sets it. Exit unless it made an OpenGL context current on Zink on KosmicKrisp
# (the renderer names both) and loaded libEGL, the gallium library, the
# Vulkan loader and the driver from lib/external, and from nowhere else. This
# shows the chain resolves inside the bundle before Wine is involved. It
# needs a KosmicKrisp device, so on a Mac without a Metal 4 GPU
# (metal4_probe) it is skipped. MESA_GALLIUM comes from check_mesa_build.
# A second run checks glPolygonOffset on the 24-bit depth buffers Zink stores
# as float (depth-bias).
check_egl_host() {
    local log="$TMP_DIR/egl.log" lib want ext_real
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host EGL check: Zink needs a KosmicKrisp device."
        return 0
    fi
    xcrun clang -O2 -o "$TMP_DIR/egl" "$REPO_DIR/smoke/egl.c"
    echo "  Running the host EGL check on lib/external/libEGL.1.dylib..."
    run_limited 60 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/egl" "$EXT_DIR/libEGL.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/egl.c did not exit within 60 seconds"
        cat "$log"
        exit 1
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/egl.c failed on the bundle's EGL (status $RUN_STATUS)"
        cat "$log"
        exit 1
    fi
    if ! grep "^egl: GL_RENDERER: zink .*MESA_KOSMICKRISP" "$log" >/dev/null; then
        echo "Error: the bundle's EGL did not give a context on Zink on KosmicKrisp"
        cat "$log"
        exit 1
    fi
    # dyld names a library by its real path, in the tree in wine.app, and not
    # through the link lib at the root of the bundle.
    ext_real=$(cd "$EXT_DIR" && pwd -P)
    for lib in libEGL.1.dylib "$MESA_GALLIUM" libvulkan.1.dylib libvulkan_kosmickrisp.dylib; do
        want="egl: loaded $ext_real/$lib"
        if ! grep -xF "$want" "$log" >/dev/null; then
            echo "Error: smoke/egl.c did not load lib/external/$lib"
            cat "$log"
            exit 1
        fi
    done
    if grep "^egl: loaded " "$log" | grep -vF "egl: loaded $ext_real/" >/dev/null; then
        echo "Error: smoke/egl.c loaded an EGL, gallium or Vulkan library from outside the bundle"
        cat "$log"
        exit 1
    fi
    grep "^egl: GL_" "$log" | sed 's/^egl: /    /'

    # glPolygonOffset on the 24-bit depth buffers Zink stores as float
    # (smoke/egl.c says how): a process of its own, so a failure names the
    # check.
    log="$TMP_DIR/egl-depth-bias.log"
    echo "  Running the host EGL depth bias check..."
    run_limited 60 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/egl" "$EXT_DIR/libEGL.1.dylib" depth-bias
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/egl.c depth-bias did not exit within 60 seconds"
        cat "$log"
        exit 1
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: glPolygonOffset on 24-bit depth buffers is wrong on the bundle's EGL (status $RUN_STATUS)"
        cat "$log"
        exit 1
    fi
    grep "^egl: depth-bias check" "$log" | sed 's/^egl: /    /'
    check_gl_host glpbo "texels copied unchanged through pixel buffer objects"
    check_gl_host glstats "pipeline statistics queries counted at once, occlusion queries over many frames, in many live query objects and past the last slot"
    check_gl_host glstats "pipeline statistics queries counted at once, occlusion queries over many frames, in many live query objects and past the last slot, under the validation layers" validation
    check_gl_host gldrawvariant "programs drawn over many frames without color writes and with glPointSize, through the variants compiled in the background"
    check_gl_cache_host
}

# check_vkalias_host: build smoke/vkalias.c for the host and run it on the
# bundle's lib/external/libvulkan.1.dylib, outside Wine, with nothing in its
# environment but HOST_ENV.
# Exit unless every word written through one buffer or image reads back
# through another bound to the same memory, with a pipeline barrier between,
# in each case smoke/vkalias.c lists: KosmicKrisp's barriers take a weaker
# visibility than they used to, and D3D12 placed resources alias memory that
# way. It compiles against the Vulkan headers build-mesa.sh installs into
# MESA_BUILD_DIR, so on a Mac with a Metal 4 GPU a bundle made from a
# MESA_DIST without that build tree stops here. It needs a KosmicKrisp
# device, so on a Mac without a Metal 4 GPU (metal4_probe) it is skipped.
check_vkalias_host() {
    local log="$TMP_DIR/vkalias.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host aliasing check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkalias.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkalias" "$REPO_DIR/smoke/vkalias.c"
    echo "  Running the host aliasing check on lib/external/libvulkan.1.dylib..."
    run_limited 60 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkalias" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkalias.c did not exit within 60 seconds"
        cat "$log"
        exit 1
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: aliased memory read back wrong on the bundle's KosmicKrisp"
        cat "$log"
        exit 1
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkalias.c could not run a case on the bundle's KosmicKrisp, a failed submit or wait included (status $RUN_STATUS)"
        cat "$log"
        exit 1
    fi
    echo "    KosmicKrisp: $(grep -c '^vkalias: .*: ok$' "$log") aliased memory cases read back"
}

# check_vkinvariance_host: build smoke/vkinvariance.c for the host and run it
# on the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a second pass whose vertex shader computes the
# same position as the first pass's, with other code around it, passes the
# EQUAL depth test on every pixel the first pass covered, with and without
# Invariant on the position, and fails it on every such pixel when its depth
# range is narrowed on purpose: KosmicKrisp compiled vertex shaders with
# Metal's fast math and left the position variant, and games that draw a
# depth prepass lost geometry that way. The limit is a few times a clean run
# with a cold shader cache, and the probe's watchdog ends a hang before it.
# Skipped like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkinvariance_host() {
    local log="$TMP_DIR/vkinvariance.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host position invariance check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkinvariance.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkinvariance" "$REPO_DIR/smoke/vkinvariance.c"
    echo "  Running the host position invariance check on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkinvariance" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkinvariance.c did not exit within 10 seconds"
        cat "$log"
        exit 1
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: two vertex shaders that compute the same position gave different depth, or the EQUAL test passed another depth, on the bundle's KosmicKrisp"
        cat "$log"
        exit 1
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkinvariance.c could not run a case on the bundle's KosmicKrisp, a failed setup, submit or wait, its watchdog or a first pass that covered too little included (status $RUN_STATUS)"
        cat "$log"
        exit 1
    fi
    echo "    KosmicKrisp: two vertex shaders with the same position give the same depth, another depth fails the EQUAL test"
}

# check_vkwaveloop_host: build smoke/vkwaveloop.c for the host and run it on
# the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a subgroup operation in a block that then
# leaves its loop covers the invocations that leave in that iteration, as
# HLSL's loops over the values of a wave need it. Metal's compiler moves the
# block behind the loop, where the operation covers all that were in it,
# unless the break has a condition Metal cannot fold (KK_WORKAROUND_9). With
# MESA_KK_DISABLE_WORKAROUNDS=9 the check has to fail. The program's 5-second
# watchdog ends a hang before the limit. Skipped like check_vkalias_host on a
# Mac without a Metal 4 GPU.
check_vkwaveloop_host() {
    local log="$TMP_DIR/vkwaveloop.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of subgroup operations that leave a loop: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkwaveloop.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkwaveloop" "$REPO_DIR/smoke/vkwaveloop.c"
    echo "  Running the host check of subgroup operations that leave a loop on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkwaveloop" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkwaveloop.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a subgroup operation before a break covered other invocations than those that leave the loop with it on the bundle's KosmicKrisp"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkwaveloop.c could not run on the bundle's KosmicKrisp, a missing feature, a failed setup, submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: subgroup operations before a break cover the invocations that leave the loop with it"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkmiplod_host: build smoke/vkmiplod.c for the host and run it on the
# bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a sampler with a nearest mip filter takes the
# upper of two equally near mips, as D3D does and Metal does not, with a LOD
# bias and with LOD clamps too, and a LOD query in a compute shader answers
# with that mip and the LOD without KosmicKrisp's step. The program's 5-second
# watchdog ends a hang before the limit. Skipped like check_vkalias_host on a
# Mac without a Metal 4 GPU.
check_vkmiplod_host() {
    local log="$TMP_DIR/vkmiplod.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of the mip a sample reads: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkmiplod.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkmiplod" "$REPO_DIR/smoke/vkmiplod.c"
    echo "  Running the host check of the mip a sample reads on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkmiplod" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkmiplod.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a sample read, or a LOD query answered with, another mip than the upper of two equally near ones on the bundle's KosmicKrisp"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkmiplod.c could not run on the bundle's KosmicKrisp, a missing feature, a failed setup, submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: samples read the upper of two equally near mips, and LOD queries agree"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkdepthbias_host: build smoke/vkdepthbias.c for the host and run it on
# the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless the depth bias of a D24 target, which is a
# 32-bit float on Apple GPUs, counts in the units D3D has for it at every
# depth, with depth clip on and off, and points, lines, written depths and a
# D32 bias stay as they are. The program's 5-second watchdog ends a hang before
# the limit. Skipped like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkdepthbias_host() {
    local log="$TMP_DIR/vkdepthbias.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of the depth bias: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkdepthbias.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkdepthbias" "$REPO_DIR/smoke/vkdepthbias.c"
    echo "  Running the host check of the depth bias on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkdepthbias" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkdepthbias.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a depth bias on the bundle's KosmicKrisp gave another depth than D3D has for it"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkdepthbias.c could not run on the bundle's KosmicKrisp, a missing feature, a failed setup, submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: the depth bias of a D24 target has D3D's unit at every depth"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkclipcache_host: build smoke/vkclipcache.c for the host and run it on
# the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a pipeline that differs from an earlier one
# only in depthClipEnable writes the right depth when both are created in one
# pipeline cache, and when the earlier one comes from saved cache data:
# KosmicKrisp adds code to the shaders for clipping and clamping both on or
# both off, but left that out of the key it caches shaders under, so the
# second pipeline got the first one's. Cache data with any one byte changed has
# to be compiled again: KosmicKrisp used such an entry, and Metal aborted or
# the draws disappeared (#713). Runs took 0.2 to 0.7 seconds, one
# with a cold shader cache 1.4; the program's watchdog ends a run that takes
# 5 seconds, and the limit is a second above it. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkclipcache_host() {
    local log="$TMP_DIR/vkclipcache.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host pipeline cache check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkclipcache.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkclipcache" "$REPO_DIR/smoke/vkclipcache.c"
    echo "  Running the host pipeline cache check on lib/external/libvulkan.1.dylib..."
    run_limited 6 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkclipcache" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkclipcache.c did not exit within 6 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a pipeline got the shaders of one with another depth clip state from a pipeline cache on the bundle's KosmicKrisp"
    elif [ "$RUN_STATUS" -eq 3 ] || [ "$RUN_STATUS" -eq 134 ] || [ "$RUN_STATUS" -eq 139 ]; then
        echo "Error: the bundle's KosmicKrisp used damaged pipeline cache data, or crashed (status $RUN_STATUS)"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkclipcache.c could not run a case on the bundle's KosmicKrisp, a wrong depth without a cache hit or a failed setup, submit or wait included (status $RUN_STATUS): $(tail -n 1 "$log")"
    else
        echo "    KosmicKrisp: pipelines that differ in the depth clip state keep their own shaders in a pipeline cache, and damaged cache data is not used"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkmemtypes_host: build smoke/vkmemtypes.c for the host and run it on
# the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless KosmicKrisp reports its one host-visible
# memory type to an instance without an engine name and to vkd3d-proton's
# "vkd3d", and to idTech's "idTech" a DEVICE_LOCAL-only type before it on
# the same heap, which a buffer and an image copy through and an image with
# HOST_TRANSFER usage cannot take: DOOM Eternal expects such a type, and
# vkd3d-proton reports a device as UMA only when every type is host visible.
# Exit too unless it reports Intel's vendor ID to Wolfenstein: Youngblood,
# whose blocks of host-visible memory are too small for it with Apple's, and
# Apple's to the rest. Skipped like check_vkalias_host on a Mac without a
# Metal 4 GPU.
check_vkmemtypes_host() {
    local log="$TMP_DIR/vkmemtypes.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host memory type check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkmemtypes.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkmemtypes" "$REPO_DIR/smoke/vkmemtypes.c"
    echo "  Running the host memory type check on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkmemtypes" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkmemtypes.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: the bundle's KosmicKrisp reported other memory types or another vendor ID than expected for an engine or application, or a copy through its DEVICE_LOCAL-only type read back wrong"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkmemtypes.c could not run a step on the bundle's KosmicKrisp, a failed submit or wait included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: one host-visible memory type, and a DEVICE_LOCAL-only one before it for idTech, and Intel's vendor ID for Wolfenstein: Youngblood"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkr64view_host: build smoke/vkr64view.c for the host and run it on the
# bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless it bound its views and the output has
# KosmicKrisp's warning about a 64-bit view of an image without atomic usage
# exactly once: every 64-bit atomic on such a view takes KosmicKrisp's lock,
# and a user's log has to say so. Skipped like check_vkalias_host on a Mac
# without a Metal 4 GPU.
check_vkr64view_host() {
    local log="$TMP_DIR/vkr64view.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include" count
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host 64-bit view check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkr64view.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkr64view" "$REPO_DIR/smoke/vkr64view.c"
    echo "  Running the host 64-bit view check on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkr64view" "$EXT_DIR/libvulkan.1.dylib"
    count=$(grep -c "storage view of an image without Metal atomic usage" "$log" || true)
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkr64view.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkr64view.c could not bind its views on the bundle's KosmicKrisp (status $RUN_STATUS)"
    elif [ "$count" -ne 1 ]; then
        echo "Error: the bundle's KosmicKrisp warned $count times about 64-bit views of an image without atomic usage, not once"
    else
        echo "    KosmicKrisp: a 64-bit view of an image without atomic usage gets one warning"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkaspectcopy_host: build smoke/vkaspectcopy.c for the host and run it
# on the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a vkCmdCopyImage of only the depth or only the
# stencil of a D32S8 image leaves the other aspect of the destination alone:
# Metal's texture-to-texture copy always copies both, and D3D12 copies single
# planes under vkd3d-proton (#440). A clean run takes well under a second; the
# program's 5-second watchdog ends a hang before the limit. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkaspectcopy_host() {
    local log="$TMP_DIR/vkaspectcopy.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host depth and stencil copy check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkaspectcopy.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkaspectcopy" "$REPO_DIR/smoke/vkaspectcopy.c"
    echo "  Running the host depth and stencil copy check on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkaspectcopy" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkaspectcopy.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a copy of only the depth or only the stencil between images left wrong values on the bundle's KosmicKrisp"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkaspectcopy.c could not run a case on the bundle's KosmicKrisp, a failed submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: $(grep -c '^vkaspectcopy: .*: ok$' "$log") image copy cases keep the depth or stencil they do not copy"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkmsaspectcopy_host: build smoke/vkmsaspectcopy.c for the host and run
# it on the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless check_vkaspectcopy_host's copies also hold for
# every sample of multisampled images, which Metal cannot copy through a buffer
# (#459), copies of such images wait for the render passes before them (#473),
# and copies between such images of different formats keep the bits (#477). A
# second run is under Metal's API validation. A clean run takes well under a
# second; the program's 5-second watchdog ends a hang before the limit. Skipped
# like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkmsaspectcopy_host() {
    local log="$TMP_DIR/vkmsaspectcopy.log"
    local validation_log="$TMP_DIR/vkmsaspectcopy-validation.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host multisampled image copy check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkmsaspectcopy.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkmsaspectcopy" "$REPO_DIR/smoke/vkmsaspectcopy.c"
    echo "  Running the host multisampled image copy check on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkmsaspectcopy" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkmsaspectcopy.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a copy between multisampled images left wrong values on the bundle's KosmicKrisp: $(tail -n 1 "$log")"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkmsaspectcopy.c could not run a case on the bundle's KosmicKrisp, a failed submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        run_limited 10 "$validation_log" "${HOST_ENV[@]}" MTL_DEBUG_LAYER=1 \
            "$TMP_DIR/vkmsaspectcopy" "$EXT_DIR/libvulkan.1.dylib"
        if [ "$RUN_STATUS" -ne 0 ]; then
            log=$validation_log
            echo "Error: smoke/vkmsaspectcopy.c passes on the bundle's KosmicKrisp, but not under Metal's API validation (status $RUN_STATUS)"
        elif ! grep -q "Metal API Validation Enabled" "$validation_log"; then
            log=$validation_log
            echo "Error: Metal's API validation was not on in the second run of smoke/vkmsaspectcopy.c"
        else
            echo "    KosmicKrisp: $(grep -c '^vkmsaspectcopy: .*: ok$' "$log") multisampled image copy cases leave the right depth, stencil and color bits, also under Metal's API validation"
            return 0
        fi
    fi
    cat "$log"
    exit 1
}

# check_vkmsstore_host: build smoke/vkmsstore.c for the host and run it on the
# bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless render passes that load, store and resolve
# attachments of 8 samples store the right samples, which Metal does not always
# do (#621), also when the driver goes on with a pass that clears them in
# another encoder (#689). A second run is under Metal's API validation, which
# does not take every store action for a pass that a barrier splits. Each run
# draws for about 5 seconds, as the fault hits only some rounds, and up to four
# times as long beside other work on the GPU; the program's 40-second watchdog
# ends a hang before the limit. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkmsstore_host() {
    local log="$TMP_DIR/vkmsstore.log"
    local validation_log="$TMP_DIR/vkmsstore-validation.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host multisampled store check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkmsstore.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkmsstore" "$REPO_DIR/smoke/vkmsstore.c"
    echo "  Running the host multisampled store check on lib/external/libvulkan.1.dylib..."
    run_limited 45 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkmsstore" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkmsstore.c did not exit within 45 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a render pass on the bundle's KosmicKrisp stored wrong samples of an attachment that it resolves (smoke/vkmsstore.c)"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkmsstore.c could not run a case on the bundle's KosmicKrisp, a failed setup, submit or wait, too few rounds or its watchdog included (status $RUN_STATUS)"
    else
        run_limited 45 "$validation_log" "${HOST_ENV[@]}" MTL_DEBUG_LAYER=1 \
            "$TMP_DIR/vkmsstore" "$EXT_DIR/libvulkan.1.dylib"
        if [ "$RUN_STATUS" -ne 0 ]; then
            log=$validation_log
            echo "Error: smoke/vkmsstore.c passes on the bundle's KosmicKrisp, but not under Metal's API validation (status $RUN_STATUS)"
        elif ! grep -q "Metal API Validation Enabled" "$validation_log"; then
            log=$validation_log
            echo "Error: Metal's API validation was not on in the second run of smoke/vkmsstore.c"
        else
            echo "    KosmicKrisp: render passes store the right 8 samples of the attachments they resolve, also under Metal's API validation"
            return 0
        fi
    fi
    cat "$log"
    exit 1
}

# check_vkendbarrier_host: build smoke/vkendbarrier.c for the host and run it
# on the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a barrier that ends its command buffer holds
# back the command buffers behind it: Metal's barriers belong to an encoder,
# and there is none after the last command (#474). A clean run takes about a
# second; the program's 8-second watchdog ends a hang before the limit.
# Skipped like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkendbarrier_host() {
    local log="$TMP_DIR/vkendbarrier.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host command buffer barrier check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkendbarrier.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkendbarrier" "$REPO_DIR/smoke/vkendbarrier.c"
    echo "  Running the host command buffer barrier check on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkendbarrier" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkendbarrier.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: writes were lost across command buffers with a barrier between them on the bundle's KosmicKrisp"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkendbarrier.c could not run a case on the bundle's KosmicKrisp, a failed submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: $(grep -c '^vkendbarrier: .*: ok$' "$log") cases keep every write across command buffers"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vksparsebc_host: build smoke/vksparsebc.c for the host and run it on
# the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless sparse images of BC formats have the standard
# block shape and hold what is copied to the tiles and mip tails bound to
# memory, with zeros and a non-resident code for the rest: vkd3d-proton backs
# every reserved BC texture with full memory when the driver has no sparse
# images of its format (#448). A clean run takes well under a second; the
# program's 5-second watchdog ends a hang before the limit. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_vksparsebc_host() {
    local log="$TMP_DIR/vksparsebc.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host sparse BC image check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vksparsebc.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vksparsebc" "$REPO_DIR/smoke/vksparsebc.c"
    echo "  Running the host sparse BC image check on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vksparsebc" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vksparsebc.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: the bundle's KosmicKrisp has no sparse images of BC formats, or their tiles hold wrong texels"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vksparsebc.c could not run a case on the bundle's KosmicKrisp, a failed submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: $(grep -c '^vksparsebc: .*: ok$' "$log") cases of sparse BC images passed"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkpassorder_host: build smoke/vkpassorder.c for the host and run it on
# the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless render passes in a row that draw to the same
# memory keep each other's colors and depth without a barrier, for a program
# with the engine name of vkd3d-proton: D3D12 orders them, and KosmicKrisp does
# so for that name (#480). It adds a barrier only when a pass draws to what one
# before it drew to, so the cases reach that memory in every way it has to
# recognize: across command buffers and submissions, through other views,
# layers and images, after resolves and after passes that were split. It also
# counts the barriers Metal gets, which shows a missing one also where no color
# is lost, and those between passes that share nothing. The program's 5-second
# watchdog ends a hang before the limit. Skipped like check_vkalias_host on a
# Mac without a Metal 4 GPU.
check_vkpassorder_host() {
    local log="$TMP_DIR/vkpassorder.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host render pass order check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkpassorder.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -lobjc -o "$TMP_DIR/vkpassorder" "$REPO_DIR/smoke/vkpassorder.c"
    echo "  Running the host render pass order check on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkpassorder" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkpassorder.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: the bundle's KosmicKrisp does not order the render passes of vkd3d-proton as it has to: colors or depth lost, or too few or too many barriers"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkpassorder.c could not run a case on the bundle's KosmicKrisp, a failed submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: $(grep -c '^vkpassorder: .*: ok$' "$log") cases of render passes in a row keep every color and depth, with the barriers they need"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkpassscissors_host: build smoke/vkpassscissors.c for the host and run it
# on the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a render pass draws every pixel right whose draws
# set more scissors than a Metal render encoder with several viewports takes,
# 65535 (#519). Metal ends the process in the draw that sets one more, which is
# status 134 here. KosmicKrisp has to go on in another encoder before, and has
# to keep a pass that needs none in one. The program's 5-second watchdog ends a
# hang before the limit. Skipped like check_vkalias_host on a Mac without a
# Metal 4 GPU.
check_vkpassscissors_host() {
    local log="$TMP_DIR/vkpassscissors.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of the scissors in a render pass: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkpassscissors.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -lobjc -o "$TMP_DIR/vkpassscissors" "$REPO_DIR/smoke/vkpassscissors.c"
    echo "  Running the host check of the scissors in a render pass on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkpassscissors" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkpassscissors.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 134 ]; then
        echo "Error: Metal ended the process in a render pass that sets many scissors on the bundle's KosmicKrisp"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a render pass that sets many scissors is wrong on the bundle's KosmicKrisp: pixels, stored values, an occlusion query or the number of encoders"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkpassscissors.c could not run a case on the bundle's KosmicKrisp, a failed submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: $(grep -c '^vkpassscissors: .*: ok$' "$log") cases of render passes that set many scissors draw every pixel"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkunusedatt_host: build smoke/vkunusedatt.c for the host and run it on
# the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless KosmicKrisp has
# VK_EXT_dynamic_rendering_unused_attachments and draws right in render passes
# with more and with fewer attachments than the pipeline names, as D3D12
# programs do under vkd3d-proton (#406). The program's 5-second watchdog ends a
# hang before the limit. Skipped like check_vkalias_host on a Mac without a
# Metal 4 GPU.
check_vkunusedatt_host() {
    local log="$TMP_DIR/vkunusedatt.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host unused attachments check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkunusedatt.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkunusedatt" "$REPO_DIR/smoke/vkunusedatt.c"
    echo "  Running the host unused attachments check on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkunusedatt" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkunusedatt.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a draw in a render pass with other attachments than its pipeline names went wrong on the bundle's KosmicKrisp, or it lacks VK_EXT_dynamic_rendering_unused_attachments"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkunusedatt.c could not run a case on the bundle's KosmicKrisp, a failed submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: $(grep -c '^vkunusedatt: .*: ok,' "$log") cases of pipelines and render passes with different attachments draw right"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkatomic64_host: build smoke/vkatomic64.c for the host and run it on
# the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless 64-bit image atomics on one texel add up when
# they reach it through two views with different base layers, or through a
# 3D view and a 2D view of a slice: KosmicKrisp emulates them under a lock
# it picks from the texel's coordinates, and took the view's coordinates
# before, so the two views took different locks and lost adds. They also have
# to add up, in bounded time, when 65536 invocations add through one view: a
# compute subgroup whose lanes all target one texel takes one lock, and with
# a lock per lane such a dispatch takes seconds (#240). The limit is
# a few times a clean run with a cold shader cache, and the probe's watchdog
# ends a hang before it. Skipped like check_vkalias_host on a Mac without a
# Metal 4 GPU.
check_vkatomic64_host() {
    local log="$TMP_DIR/vkatomic64.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host 64-bit image atomics check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkatomic64.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkatomic64" "$REPO_DIR/smoke/vkatomic64.c"
    echo "  Running the host 64-bit image atomics check on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkatomic64" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkatomic64.c did not exit within 10 seconds"
        cat "$log"
        exit 1
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: 64-bit image atomics on one texel lost adds on the bundle's KosmicKrisp"
        cat "$log"
        exit 1
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkatomic64.c could not run a case on the bundle's KosmicKrisp, a missing feature, a failed setup, submit or wait or its watchdog included (status $RUN_STATUS)"
        cat "$log"
        exit 1
    fi
    echo "    KosmicKrisp: $(grep -c '^vkatomic64: .*: ok' "$log") cases of 64-bit image atomics on one texel add up"
}

# check_vkatomic64lanes_host: build smoke/vkatomic64lanes.c for the host and
# run it as check_vkatomic64_host runs smoke/vkatomic64.c. Exit unless 64-bit
# adds, maximums and compare-exchanges of every invocation of a compute
# dispatch on one buffer word, shared word or texel leave the right word and
# return values that fit a serial order of all the operations, also with
# lanes that leave a loop one after another, lanes that returned early and a
# last subgroup of 16 lanes. KosmicKrisp applies the operations of a subgroup
# whose lanes all target one address under one lock, from the lanes its
# SIMD-group functions see as active (#240). The program also checks that it
# does so in lane order (its exit status 3): that check pins the order of
# KosmicKrisp's subgroup lock, the only sign that the buffer and shared cases
# ran it, and has to change with the lowering. Clean runs with no shader
# cache took 0.63 and 0.23 s; the limit is a few times that, and the probe's
# watchdog ends a hang before it. Skipped like check_vkalias_host on a Mac
# without a Metal 4 GPU.
check_vkatomic64lanes_host() {
    local log="$TMP_DIR/vkatomic64lanes.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of 64-bit atomics on one word per subgroup: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkatomic64lanes.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkatomic64lanes" "$REPO_DIR/smoke/vkatomic64lanes.c"
    echo "  Running the host check of 64-bit atomics on one word per subgroup on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkatomic64lanes" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkatomic64lanes.c did not exit within 10 seconds"
        cat "$log"
        exit 1
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: 64-bit atomics on one word gave a wrong word or wrong returned values on the bundle's KosmicKrisp"
        cat "$log"
        exit 1
    elif [ "$RUN_STATUS" -eq 3 ]; then
        echo "Error: the bundle's KosmicKrisp gave 64-bit atomics on one word results that fit a serial order, but not the lane order of its subgroup lock; smoke/vkatomic64lanes.c pins that order and has to change with kk_nir_lower_atomic64.c"
        cat "$log"
        exit 1
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkatomic64lanes.c could not run a case on the bundle's KosmicKrisp, a missing feature, a failed setup, submit or wait or its watchdog included (status $RUN_STATUS)"
        cat "$log"
        exit 1
    fi
    echo "    KosmicKrisp: $(grep -c '^vkatomic64lanes: .*: ok' "$log") cases of 64-bit atomics on one word fit a serial order and the lane order of the subgroup lock"
}

# check_vkatomic64umax_host: build smoke/vkatomic64umax.c for the host and
# run it as check_vkatomic64_host runs smoke/vkatomic64.c. Exit unless 64-bit
# image maximums with an unused result, every lane on one texel with its own
# value, leave the largest value on an image with Metal atomic usage and on
# one without. KosmicKrisp runs this form natively on the first and under
# its lock on the second while no other 64-bit image atomic of the device
# takes the lock; Unreal Engine 5's Nanite rasterizers use only this form
# (#170). The program's device has no other such atomic, and the output must
# have KosmicKrisp's warning about a 64-bit view of an image without atomic
# usage once, after the line that says the first image's descriptor was
# written: the warning comes from the bit the shader's branch reads. The
# program prints the time of a contended dispatch on each image; nothing
# checks it. The limit is a few times a clean run with a cold shader cache,
# and the probe's watchdog ends a hang before it. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkatomic64umax_host() {
    local log="$TMP_DIR/vkatomic64umax.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include" counts
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of 64-bit image maximums with an unused result: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkatomic64umax.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkatomic64umax" "$REPO_DIR/smoke/vkatomic64umax.c"
    echo "  Running the host check of 64-bit image maximums with an unused result on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkatomic64umax" "$EXT_DIR/libvulkan.1.dylib"
    # The warnings before and after the marker line.
    counts=$(awk '/^vkatomic64umax: wrote the descriptor of the image with atomic usage$/ { after = 1 }
        /storage view of an image without Metal atomic usage/ { if (after) a++; else b++ }
        END { print b + 0, a + 0, after + 0 }' "$log")
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkatomic64umax.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: 64-bit image maximums with an unused result left another value than the largest on the bundle's KosmicKrisp"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkatomic64umax.c could not run a case on the bundle's KosmicKrisp, a missing feature, a failed setup, submit or wait or its watchdog included (status $RUN_STATUS)"
    elif [ "$counts" != "0 1 1" ]; then
        echo "Error: the bundle's KosmicKrisp did not warn about the 64-bit view of an image without atomic usage exactly once, after the descriptor of the image with atomic usage (warnings before, after, marker seen: $counts)"
    else
        sed -n 's/^vkatomic64umax: \(.*\): ok, .*; \([0-9]*\) invocations take \(.*\) ms from .*/    KosmicKrisp: 64-bit image maximums with an unused result, \1: the largest value; \2 invocations in \3 ms/p' "$log"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkcoherent_host: build smoke/vkcoherent.c for the host and run it on
# the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless dispatches whose workgroups wait for each
# other's stores to a coherent buffer finish, with a subgroup prefix sum in the
# loop and with only barriers of the workgroup's memory. The culling of Unreal
# Engine 5's Nanite has this shape (#170). KosmicKrisp's shuffles for the
# prefix sum kept workgroups from running, and so did starting all of them at
# one time when the turns compute much and registers are held over the loop,
# also when the dispatch is indirect or predicated (#653), and Metal's coherent
# loads missed stores. Workgroups that all wait for the last one to start have
# to meet, so those must not start in parts, and neither must those that read
# their number. Exit too unless workgroups that wait in a loop without a
# barrier for a store to a coherent image or texel buffer see it soon, which
# Metal's loads from textures did not (#523), also through a second, read-only
# variable, whose load the driver did once before the loop (#624), and unless a
# workgroup's invocations all get a lock that each releases before a break,
# which Metal did after the loop (#524). A loop whose compare-exchange has its
# result used after the loop has to compile, which Metal refused (#615), and
# count right. Exit too if a workgroup reads an old message of another after a
# group barrier with the memory scope of the device (#652). The shaders give
# up after a bounded number of turns, so a fault fails the check and does not
# hang the GPU. The limit is a little above the program's own watchdog.
# Skipped like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkcoherent_host() {
    local log="$TMP_DIR/vkcoherent.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of workgroups that wait for each other: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkcoherent.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -framework Foundation -framework IOKit -framework Metal \
        -o "$TMP_DIR/vkcoherent" "$REPO_DIR/smoke/vkcoherent.c" "$REPO_DIR/smoke/gpucores.m"
    echo "  Running the host check of workgroups that wait for each other on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkcoherent" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkcoherent.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: workgroups that wait for each other's stores to a coherent buffer, image or texel buffer, or for a lock, did not finish on the bundle's KosmicKrisp, or one read an old message of another"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkcoherent.c could not run a round on the bundle's KosmicKrisp, a shader that Metal refused, a failed setup, submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: $(grep -c '^vkcoherent: .* groups: ok' "$log") dispatches of workgroups that wait for each other's stores to a coherent buffer, image or texel buffer, or for a lock, or that use the result of a compare-exchange loop, finished"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vktexelorder_host: build smoke/vktexelorder.c for the host and run it
# on the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless an invocation's atomics, stores and reads of a
# texel keep their order, in a loop, across a group barrier and with an atomic
# store too, on 32-bit and 64-bit images and texel buffers (#488).
# A clean run takes less than a second; the program's 5-second watchdog ends a
# hang before the limit. Skipped like check_vkalias_host on a Mac without a
# Metal 4 GPU.
check_vktexelorder_host() {
    local log="$TMP_DIR/vktexelorder.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of the order of accesses to a texel: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vktexelorder.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vktexelorder" "$REPO_DIR/smoke/vktexelorder.c"
    echo "  Running the host check of the order of accesses to a texel on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vktexelorder" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vktexelorder.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: accesses to a texel took effect in another order than the shader's on the bundle's KosmicKrisp"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vktexelorder.c could not run a case on the bundle's KosmicKrisp, a failed submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: $(grep -c '^vktexelorder: .*: ok$' "$log") cases keep the order of a shader's accesses to a texel"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vksamplewrites_host: build smoke/vksamplewrites.c for the host and run it
# on the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless fragment shaders that write memory are right on
# targets with more than one sample, for which Metal runs them once per sample: a
# load from an image finds the shader's own store (#570), also from a coherent
# image (#523), an atomic counts a pixel once (#576), a discarded pixel writes
# nothing (#592), and a loop that adds with a compare and exchange ends (#570),
# also in a discarded pixel (#592) and in one that does not cover the sample
# (#618). So does one that waits for its own atomic through a read-only view
# (#624). 64-bit atomics on one word count each run once (#622), and so do
# subgroup operations, also with early tests (#713), and a pipeline statistics
# query (#636), which counts a
# pixel once for a shader that does not use the sample, also with blending and
# a depth test, and leaves out the samples that are not in the sample mask
# (#671). With forced early tests it counts each run once as well (#701). No
# shader that writes memory runs for the samples outside the mask, also on a
# target with one sample, and they keep their color, also with early tests and a
# discard, and so do the samples outside the mask that the shader writes (#713).
# FragCoord stays at the center of the pixel with a Centroid
# decoration (#672).
# The loops give up after a bounded number of turns, so a fault fails the check
# and does not hang the GPU; only the driver's lock of the 64-bit atomics can.
# The program's 10-second watchdog ends a hang before the limit. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_vksamplewrites_host() {
    local log="$TMP_DIR/vksamplewrites.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of memory writes on multisampled targets: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vksamplewrites.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vksamplewrites" "$REPO_DIR/smoke/vksamplewrites.c"
    echo "  Running the host check of memory writes on multisampled targets on lib/external/libvulkan.1.dylib..."
    run_limited 15 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vksamplewrites" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vksamplewrites.c did not exit within 15 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a fragment shader that writes memory went wrong on a multisampled target on the bundle's KosmicKrisp"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vksamplewrites.c could not run a case on the bundle's KosmicKrisp, a missing feature, a failed submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: $(grep -c '^vksamplewrites: .*: ok,' "$log") cases of fragment shaders that write memory on multisampled targets are right"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkearlywrites_host: build smoke/vkearlywrites.c for the host and run it
# on the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a fragment shader with early_fragment_tests keeps
# its writes to images and texel buffers at 1, 2, 4 and 8 samples, with and
# without a depth test, those outside of its views change nothing, and an
# occlusion query counts the samples it discards (#635). Writes to an
# R32G32_UINT and an R8G8B8A8_UNORM image with a depth test or a discard are
# still lost at more than one sample, and not checked. A GPU hang ends at the
# program's 3-second wait for a fence, any other at its 15-second watchdog. A
# run takes 0.5 seconds, and 3.1 to 3.3 when macOS has not compiled its shaders
# before, as after a change of the MSL that KosmicKrisp writes. Such a run beside
# another build did not end within 5 seconds.
# Skipped like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkearlywrites_host() {
    local log="$TMP_DIR/vkearlywrites.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of writes with early fragment tests: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkearlywrites.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkearlywrites" "$REPO_DIR/smoke/vkearlywrites.c"
    echo "  Running the host check of writes with early fragment tests on lib/external/libvulkan.1.dylib..."
    run_limited 20 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkearlywrites" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkearlywrites.c did not exit within 20 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a fragment shader with early fragment tests loses writes, or a query samples, on the bundle's KosmicKrisp"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkearlywrites.c could not run a case on the bundle's KosmicKrisp, a missing feature, a failed submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: $(grep -c '^vkearlywrites: .*: ok,' "$log") draws with early fragment tests keep their writes at 1 to 8 samples"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vktimestamp_host: build smoke/vktimestamp.c for the host and run it on
# the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a timestamp at ALL_COMMANDS, outside or inside
# a render pass, reads after a long dispatch, draw or copy recorded before it,
# 64 such timestamps in a row are all written in order, and a run of 4096
# timestamps at NONE is available and reads no later than one at ALL_COMMANDS
# after it, also when the run writes the even queries first and then the odd
# ones, and when a vkCmdCopyQueryPoolResults in the same command buffer reads
# the run, which has to copy what vkGetQueryPoolResults reads: D3D12 timestamp
# queries under vkd3d-proton and GL_TIMESTAMP under Zink time GPU work with
# them, and vkd3d-proton fills a D3D12 timestamp query heap with such a run.
# The program sizes its work by the CPU's clock, so a busy machine can leave a
# case inconclusive (status 2), which fails the step as a failed case does: a
# KosmicKrisp whose timestamps do not wait for render work leaves its draw
# cases inconclusive, not failed. Clean runs without the none-run-interleaved
# and none-run-copied cases took 2.5 to 3.3 seconds; those two add a submit
# each of a 4096-timestamp run, which bench/kk.c's timestamps-none times at
# about 0.1 s, so a clean run is about 3.5 seconds at most. With every round
# of its 8 timed cases run twice, a run is bounded at about 6.5 seconds: 7
# rounds of an empty, a reference and a test interval, each of the last two at
# most twice the 10 ms the work is sized to, twice, plus the sizing and the
# exact cases. The program's watchdog ends a submit that does not finish
# within 5 seconds. The limit is about 3 times the slowest clean run, above
# that bound. Skipped like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vktimestamp_host() {
    local log="$TMP_DIR/vktimestamp.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host timestamp check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vktimestamp.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vktimestamp" "$REPO_DIR/smoke/vktimestamp.c"
    echo "  Running the host timestamp check on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vktimestamp" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vktimestamp.c did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a timestamp read before the work recorded ahead of it, or was not written, on the bundle's KosmicKrisp: $(tail -n 1 "$log")"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vktimestamp.c could not run a case on the bundle's KosmicKrisp or a case was inconclusive (status $RUN_STATUS): $(tail -n 1 "$log")"
    else
        echo "    KosmicKrisp: $(grep -c '^vktimestamp: .*: ok$' "$log") timestamp cases read after the work before them and write every timestamp"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vksplit_host: build smoke/vksplit.c for the host and run it on the
# bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a render pass with timestamps before and
# between its draws keeps what it draws and counts its occlusion and
# statistics queries as without them, with a single-sample and a resolved
# 4-sample color attachment, a resolved depth-stencil attachment, two views,
# and suspended and resumed: KosmicKrisp ends its Metal render encoder for
# such a timestamp and starts another at the next draw, which has to store
# and load the attachments and carry the queries over. Also exit unless a
# pass whose depth attachment is read-only and sampled while stencil is
# written keeps every sampled texel, depth and stencil value across the split
# a vkCmdDrawIndirectCount makes: no application barrier orders the draws
# after the split with the store before it. Also exit unless indexed
# triangle lists with primitive restart, one in a pass and one after a
# geometry shader draw in the next pass, give the colors they give without
# restart: the second list's index unroll must not reset the geometry heap
# under the geometry shader's output before the draw that reads it. Also exit
# unless a draw still samples the texture pushed to descriptor set 0 before a
# vkCmdBlitImage2 or a pass that KosmicKrisp resolves with a shader, for which
# it pushes descriptors of its own (#477). A second run is under Metal's API
# validation, which ends the program on a call Metal does not allow, such as a
# store action without a resolve for an attachment that has a resolve texture
# (#394). Clean runs took 0.15 to 0.3 seconds on a MESA_DIST and 0.3 to 0.5
# seconds in the bundle step before those scenarios, which add five submits;
# the program's watchdog ends a run that takes 5 seconds, so the limit is a
# second above the watchdog instead of 3 times the slowest clean run: the
# program's own line says why it stopped. Skipped like check_vkalias_host on
# a Mac without a Metal 4 GPU.
check_vksplit_host() {
    local log="$TMP_DIR/vksplit.log" validation_log="$TMP_DIR/vksplit-validation.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of render passes split by a timestamp: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vksplit.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vksplit" "$REPO_DIR/smoke/vksplit.c"
    echo "  Running the host check of render passes split by a timestamp on lib/external/libvulkan.1.dylib..."
    run_limited 6 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vksplit" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vksplit.c did not exit within 6 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a timestamp, an indirect-count draw or an unrolled draw inside a render pass changed what it drew or what its queries counted, or a blit or resolve changed the pushed descriptors, on the bundle's KosmicKrisp: $(tail -n 1 "$log")"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vksplit.c could not run a scenario on the bundle's KosmicKrisp, a failed setup, submit or wait included (status $RUN_STATUS): $(tail -n 1 "$log")"
    else
        run_limited 6 "$validation_log" "${HOST_ENV[@]}" MTL_DEBUG_LAYER=1 \
            "$TMP_DIR/vksplit" "$EXT_DIR/libvulkan.1.dylib"
        if [ "$RUN_STATUS" -ne 0 ]; then
            log=$validation_log
            echo "Error: smoke/vksplit.c passes on the bundle's KosmicKrisp, but not under Metal's API validation (status $RUN_STATUS)"
        elif ! grep -q "Metal API Validation Enabled" "$validation_log"; then
            log=$validation_log
            echo "Error: Metal's API validation was not on in the second run of smoke/vksplit.c"
        else
            echo "    KosmicKrisp: $(grep -c '^vksplit: .*: ok$' "$log") render passes split by timestamps or an indirect-count draw keep their attachments, queries and sampled depth, unrolled draws after a geometry shader draw keep its output, and pushed descriptors outlast blits and resolves, also under Metal's API validation"
            return 0
        fi
    fi
    cat "$log"
    exit 1
}

# check_vkstatsfs_host: build smoke/vkstatsfs.c for the host and run it on the
# bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a fragment shader invocations query begun and
# ended outside a render pass becomes available, in each of 100 rounds, only
# with the count of every fragment of its draw: vkd3d-proton ends its render
# pass before it ends a D3D12 pipeline statistics query, and a KosmicKrisp
# that writes the availability without waiting for the fragment work returns
# part of the count. Clean runs took 0.4 to 1.8 seconds. Its 100 rounds of at
# most twice the 10 ms each is sized to, plus the sizing, bound a run at
# about 2.5 seconds, and the program's watchdog ends a round that does not
# finish within 5 seconds. The limit is about 3 times the slowest clean run,
# and a second above the watchdog. Skipped like check_vkalias_host on a Mac
# without a Metal 4 GPU.
check_vkstatsfs_host() {
    local log="$TMP_DIR/vkstatsfs.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host statistics query check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkstatsfs.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkstatsfs" "$REPO_DIR/smoke/vkstatsfs.c"
    echo "  Running the host statistics query check on lib/external/libvulkan.1.dylib..."
    run_limited 6 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkstatsfs" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkstatsfs.c did not exit within 6 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a statistics query ended outside a render pass became available before its count was complete on the bundle's KosmicKrisp: $(tail -n 1 "$log")"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkstatsfs.c could not run on the bundle's KosmicKrisp, a missing feature or a failed setup, submit or wait included (status $RUN_STATUS): $(tail -n 1 "$log")"
    else
        echo "    KosmicKrisp: a statistics query ended outside a render pass has the count of every fragment"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkmsltext_host: build smoke/vkmsltext.c for the host and run it on the
# bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c, with MESA_KK_DEBUG=msl and MESA_LOG_FILE added, so that
# KosmicKrisp writes each MSL text it makes into a file the program measures.
# Exit unless render pipelines whose fragment shader's MSL text is about
# 144 KiB write that text once at create, without the one that counts
# invocations, and keep less than 0.5 times it in the heap, the pipeline
# cache data of one of them is at most 128 KiB and gives it again without
# compiling, and they still draw right, also under a fragment shader
# invocations query and when created again from vkGetPipelineCacheData.
# KosmicKrisp kept each text in a buffer of up to twice its length and copied
# the fragment shader's texts into the vertex shader, which held gigabytes in
# a D3D12 game (#311); it kept the text uncompressed, and Mesa's Vulkan
# runtime wrote each stage's NIR into the cache data, which ran a game that
# warms up its pipelines out of memory (#368). Expected on an Apple M5 Max:
# 2.95 times the text with neither half of the #311 fix, 2.12 with the
# shorter buffer alone, 1.89 with the move alone, 1.06 with both, 0.22 with
# the text compressed; cache data 329199 bytes before #368, 64622 after. With
# the fragment shader's NIR kept in place of the text that counts, 0.3 times
# the one text that is left and 43283 bytes.
# Clean runs took 0.2 to 0.5 seconds, a cold shader cache included; the
# program's watchdog ends a run that takes 5 seconds, so the limit is a
# second above it.
# Skipped like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkmsltext_host() {
    local log="$TMP_DIR/vkmsltext.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host MSL text check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkmsltext.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkmsltext" "$REPO_DIR/smoke/vkmsltext.c"
    echo "  Running the host MSL text check on lib/external/libvulkan.1.dylib..."
    run_limited 6 "$log" "${HOST_ENV[@]}" \
        MESA_KK_DEBUG=msl MESA_LOG_FILE="$TMP_DIR/vkmsltext-msl.log" \
        "$TMP_DIR/vkmsltext" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkmsltext.c did not exit within 6 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: the bundle's KosmicKrisp keeps too much of a render pipeline's MSL text, writes the text that counts invocations at create, writes too much pipeline cache data, or cannot create a pipeline from that data without compiling: $(grep -e ' times their extra MSL text' -e ' large MSL texts, not one each' -e ' bytes of pipeline cache data' -e ' from the cache data without compiling' "$log")"
    elif [ "$RUN_STATUS" -eq 3 ]; then
        echo "Error: a render pipeline drew wrong on the bundle's KosmicKrisp, under a fragment shader invocations query or when created from pipeline cache data"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkmsltext.c could not run on the bundle's KosmicKrisp, MSL texts of other sizes than it needs, a missing feature or a failed setup, submit or wait included (status $RUN_STATUS): $(tail -n 1 "$log")"
    else
        echo "    KosmicKrisp: $(sed -n 's/^vkmsltext: the large pipelines keep \([0-9.]*\) times their extra MSL text.*/render pipelines keep \1 times their MSL text/p' "$log"), $(sed -n 's/^vkmsltext: \([0-9]*\) bytes of pipeline cache data.*/\1 bytes of cache data/p' "$log"), and draw right from it"
        return 0
    fi
    cat "$log"
    grep -sE '^MESA[^ ]*: (error|warning):' "$TMP_DIR/vkmsltext-msl.log" || true
    exit 1
}

# check_vkminmax_host: build smoke/vkminmax.c for the host and run it on the
# bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c, with MESA_KK_DEBUG=emulate_minmax,msl and MESA_LOG_FILE
# added: KosmicKrisp then emulates samplers with a min or max reduction, as it
# has to before Apple family 10, and writes each MSL text it makes into a file
# the program measures. Exit unless a sample takes at most 2 KB of that text,
# and samplers with a min and a max, which another thread creates after the
# pipelines, read the right values in a dispatch and a draw of a command
# buffer that is submitted again. The emulation took 17 KB in each sample, and
# Metal 17 seconds for a shader with 208 of them (#725). The program's
# 5-second watchdog ends a hang before the limit. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkminmax_host() {
    local log="$TMP_DIR/vkminmax.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of min and max samplers: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkminmax.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkminmax" "$REPO_DIR/smoke/vkminmax.c"
    echo "  Running the host check of min and max samplers on lib/external/libvulkan.1.dylib..."
    run_limited 6 "$log" "${HOST_ENV[@]}" \
        MESA_KK_DEBUG=emulate_minmax,msl MESA_LOG_FILE="$TMP_DIR/vkminmax-msl.log" \
        "$TMP_DIR/vkminmax" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkminmax.c did not exit within 6 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a sampler read another average, minimum or maximum than that of its texels with the emulation of the bundle's KosmicKrisp"
    elif [ "$RUN_STATUS" -eq 3 ]; then
        echo "Error: the bundle's KosmicKrisp writes too much MSL text for a sample that may have a min or max sampler: $(grep ' bytes of MSL text per sample' "$log")"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkminmax.c could not run on the bundle's KosmicKrisp, a driver without the emulation, a missing feature, a failed setup, submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: emulated min and max samplers read the right values, at $(sed -n 's/^vkminmax: \([0-9]* bytes of MSL text per sample\).*/\1/p' "$log")"
        return 0
    fi
    cat "$log"
    grep -sE '^MESA[^ ]*: (error|warning):' "$TMP_DIR/vkminmax-msl.log" || true
    exit 1
}

# check_vkhidden_host: build smoke/vkhidden.m for the host and run it on the
# bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless 100 rounds of presents to a window that is
# ordered out right after it was shown, each swapchain destroyed right after
# its present, keep the device: the present blit to such a window is still
# waiting for its drawable then, and a KosmicKrisp that frees what the blit
# uses loses the device (mach9 #236), in about one round in five. The
# program opens windows and stops at the first lost device. A clean run
# takes 2 to 3 seconds; the limit is about three times that. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkhidden_host() {
    local log="$TMP_DIR/vkhidden.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host hidden window present check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkhidden.m; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -O2 -I "$headers" -framework AppKit -framework Metal -framework QuartzCore \
        -o "$TMP_DIR/vkhidden" "$REPO_DIR/smoke/vkhidden.m"
    echo "  Running the host hidden window present check on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkhidden" "$EXT_DIR/libvulkan.1.dylib" 100
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkhidden.m did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: the bundle's KosmicKrisp lost the device after a present to a hidden window"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkhidden.m could not run its presents on the bundle's KosmicKrisp (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: $(sed -n 's/^vkhidden: \([0-9]*\) rounds.*/\1/p' "$log") rounds of presents to hidden windows keep the device"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkhang_host: build smoke/vkhang.c for the host and run its cases on
# the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c, each in a process of its own. Exit unless a compute
# dispatch that does not end loses the device 9 to 20 s after its submit,
# with KosmicKrisp's message once, which has to count one outstanding
# command buffer, name no wait and name the dispatch's shader by the hash
# vkd3d-proton would give it, and ends the creation of a pipeline with a
# 64-bit image atomic and a submit that wait for the dispatch (#546); and
# unless a submit that waits 12 s for a host signal, run once the first
# process is gone, completes without losing the device, with one warning
# about the wait for its signal and one about the held-back submit's wait
# for the host signal, each of which has to give a pending value below the
# waited one, no outstanding command buffer and no wait of the queue. A
# Metal 4 queue lets such a dispatch run on with no error, and a wait on
# the signals after it never returned (#336). Metal cannot cancel the
# dispatch, so the hang process ends without vkDestroyDevice, and its exit
# ends the GPU work; the held case's 12 s hold-back keeps its command
# buffer from queueing behind it. The cases take about 10 and 12 s; each
# limit is about 3 times that, a little above the program's own watchdog.
# Skipped like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkhang_host() {
    local log="$TMP_DIR/vkhang-hang.log" held_log="$TMP_DIR/vkhang-held.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include" count
    local lost="A command buffer did not complete within 10 s;"
    local loops="last shaders with loops: CS 0336033603360336.dxil)"
    local waits="A wait for a semaphore has lasted 10 s:" waits_count
    local held="A wait for a semaphore signal to be submitted has lasted 10 s:"
    local idle="value 1 (signaled 0, pending 0), command buffers outstanding: 0, waits since the last commit: none"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host GPU hang check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkhang.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkhang" "$REPO_DIR/smoke/vkhang.c"
    echo "  Running the host GPU hang check on lib/external/libvulkan.1.dylib (about 23 s)..."
    run_limited 33 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkhang" "$EXT_DIR/libvulkan.1.dylib" hang
    count=$(grep -c "$lost" "$log" || true)
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkhang.c hang did not exit within 33 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: the bundle's KosmicKrisp kept a compute dispatch that does not end for 20 s without losing the device"
    elif [ "$RUN_STATUS" -eq 4 ]; then
        echo "Error: the bundle's KosmicKrisp ended the wait on a compute dispatch that does not end otherwise than with a lost device 9 to 20 s after the submit"
    elif [ "$RUN_STATUS" -eq 5 ]; then
        echo "Error: beside a compute dispatch that does not end, the bundle's KosmicKrisp did not keep the creation of a pipeline with a 64-bit image atomic and a later submit waiting until the device was lost and end both then"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkhang.c could not run its hang case on the bundle's KosmicKrisp, a missing feature, a failed setup or submit or its watchdog included (status $RUN_STATUS)"
    elif [ "$count" -ne 1 ]; then
        echo "Error: the bundle's KosmicKrisp printed its message about a command buffer that did not complete $count times, not once"
    elif ! grep "$lost" "$log" | grep "command buffers outstanding: 1, waits: none" >/dev/null; then
        echo "Error: the bundle's KosmicKrisp did not say that the command buffer that did not complete was the only one and waited for nothing"
    elif ! grep "$lost" "$log" | grep -F "$loops" >/dev/null; then
        echo "Error: the bundle's KosmicKrisp did not name the shader of the compute dispatch that does not end"
    else
        run_limited 40 "$held_log" "${HOST_ENV[@]}" \
            "$TMP_DIR/vkhang" "$EXT_DIR/libvulkan.1.dylib" held
        log=$held_log
        waits_count=$(grep -c "$waits" "$log" || true)
        count=$(grep -c "$held" "$log" || true)
        if [ "$RUN_STATUS" -eq 142 ]; then
            echo "Error: smoke/vkhang.c held did not exit within 40 seconds"
        elif [ "$RUN_STATUS" -eq 3 ]; then
            echo "Error: the bundle's KosmicKrisp lost the device, or did not complete the work, on a submit that waited 12 s for a host signal"
        elif [ "$RUN_STATUS" -ne 0 ]; then
            echo "Error: smoke/vkhang.c could not run its held case on the bundle's KosmicKrisp, a missing feature, a failed setup or submit or its watchdog included (status $RUN_STATUS)"
        elif [ "$waits_count" -ne 1 ]; then
            echo "Error: the bundle's KosmicKrisp printed its warning about a wait of 10 s for a semaphore $waits_count times, not once"
        elif ! grep "$waits" "$log" | grep -F "$idle" >/dev/null; then
            echo "Error: the bundle's KosmicKrisp did not say that nothing submitted signals the value of the wait of 10 s"
        elif [ "$count" -ne 1 ]; then
            echo "Error: the bundle's KosmicKrisp printed its warning about a submit held back for 10 s $count times, not once"
        elif ! grep "$held" "$log" | grep -F "$idle" >/dev/null; then
            echo "Error: the bundle's KosmicKrisp did not say that nothing signaled the value the held-back submit waits for"
        else
            echo "    KosmicKrisp: a compute dispatch that does not end loses the device after 10 s, with its shader named, and ends the pipeline creation and the submit that wait for it, a submit held 12 s for a host signal does not, and both say what the wait is for"
            return 0
        fi
    fi
    cat "$log"
    exit 1
}

# check_vkbind_host: build smoke/vkbind.m for the host and run its cases on
# the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c, each in a process of its own. Exit unless the device is
# lost, with KosmicKrisp's error line, when the Metal command buffer of a
# sparse bind fails, and unless vkDestroyDevice waits for that command buffer
# when Metal reports its completion 1 s late. KosmicKrisp did not track it, so
# a failed or stuck bind left the waits behind it without an error (#525). The
# program puts both faults in at Metal's interface in its own process. The 10 s
# limit for command buffers, which counts for a bind too, is
# check_vkhang_host's. The cases take well under a second and about 1 s; the
# program's watchdog ends one after 8 seconds, so the limit is a second above
# it. Skipped like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkbind_host() {
    local log case
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host sparse bind tracking check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkbind.m; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -O2 -I "$headers" -framework Foundation -framework Metal \
        -o "$TMP_DIR/vkbind" "$REPO_DIR/smoke/vkbind.m"
    echo "  Running the host sparse bind tracking check on lib/external/libvulkan.1.dylib..."
    for case in error destroy; do
        log="$TMP_DIR/vkbind-$case.log"
        run_limited 9 "$log" "${HOST_ENV[@]}" \
            "$TMP_DIR/vkbind" "$EXT_DIR/libvulkan.1.dylib" "$case"
        if [ "$RUN_STATUS" -eq 0 ]; then
            if [ "$case" = error ] && ! grep -q 'Command queue error: .*put in by vkbind' "$log"; then
                echo "Error: the bundle's KosmicKrisp lost the device after the command buffer of a sparse bind failed, but did not print Metal's error"
            else
                continue
            fi
        elif [ "$RUN_STATUS" -eq 142 ]; then
            echo "Error: smoke/vkbind.m $case did not exit within 9 seconds"
        elif [ "$RUN_STATUS" -eq 1 ] && [ "$case" = error ]; then
            echo "Error: the bundle's KosmicKrisp kept the device after the command buffer of a sparse bind failed"
        elif [ "$RUN_STATUS" -eq 1 ]; then
            echo "Error: vkDestroyDevice of the bundle's KosmicKrisp did not wait for the command buffer of a sparse bind"
        else
            echo "Error: smoke/vkbind.m could not run its $case case on the bundle's KosmicKrisp, a missing feature, a failed setup or bind or its watchdog included (status $RUN_STATUS)"
        fi
        cat "$log"
        exit 1
    done
    echo "    KosmicKrisp: a sparse bind whose command buffer fails loses the device, and vkDestroyDevice waits for one that is still running"
}

# check_vkscratch_host: build smoke/vkscratch.c for the host and run its draw
# and dispatch cases on the bundle's lib/external/libvulkan.1.dylib as
# check_vkalias_host runs smoke/vkalias.c, each in a process of its own.
# Exit unless a fragment and a compute shader whose bounded loops compare
# against a never-written element of a private array end within 5 s with
# the color they write last, and unless the MSL KosmicKrisp prints for them
# under MESA_KK_DEBUG=msl declares its scratch array with an initializer.
# KosmicKrisp left that array uninitialized on macOS 27, and the Metal
# compiler of macOS 27.0.1 dropped the exits of such loops (#370); macOS 27.3
# on an M5 Max keeps them, so only the declaration tells there. A case
# without a scratch array in its MSL fails too: the check would no longer
# test the declaration. A clean case takes well under a second; work that
# does not end runs until the program's exit, which its watchdog forces 7 s
# after the start. Each limit is 2 s above that. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkscratch_host() {
    local log msl case what
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host uninitialized private array check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkscratch.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkscratch" "$REPO_DIR/smoke/vkscratch.c"
    echo "  Running the host uninitialized private array check on lib/external/libvulkan.1.dylib..."
    for case in draw dispatch; do
        log="$TMP_DIR/vkscratch-$case.log"
        msl="$TMP_DIR/vkscratch-$case-msl.log"
        what="fragment"
        [ "$case" = dispatch ] && what="compute"
        rm -f "$msl"
        run_limited 9 "$log" "${HOST_ENV[@]}" \
            MESA_KK_DEBUG=msl MESA_LOG_FILE="$msl" \
            "$TMP_DIR/vkscratch" "$EXT_DIR/libvulkan.1.dylib" "$case"
        if [ "$RUN_STATUS" -eq 0 ]; then
            if grep -Eq 'uchar scratch\[[0-9]+\];' "$msl"; then
                echo "Error: the bundle's KosmicKrisp declares the MSL scratch array of a $what shader without an initializer: $(grep -Eo 'uchar scratch\[[0-9]+\];' "$msl" | head -n 1)"
            elif ! grep -q 'uchar scratch\[' "$msl"; then
                echo "Error: the MSL the bundle's KosmicKrisp printed for smoke/vkscratch.c $case declares no scratch array, so the check cannot see its initializer"
            else
                continue
            fi
        elif [ "$RUN_STATUS" -eq 142 ]; then
            echo "Error: smoke/vkscratch.c $case did not exit within 9 seconds"
        elif [ "$RUN_STATUS" -eq 1 ]; then
            echo "Error: on the bundle's KosmicKrisp a $what shader that reads a never-written element of a private array did not end within 5 s"
        elif [ "$RUN_STATUS" -eq 3 ]; then
            echo "Error: on the bundle's KosmicKrisp a $what shader that reads a never-written element of a private array ended with a wrong color"
        else
            echo "Error: smoke/vkscratch.c could not run its $case case on the bundle's KosmicKrisp, a failed setup or submit or its watchdog included (status $RUN_STATUS)"
        fi
        cat "$log"
        exit 1
    done
    echo "    KosmicKrisp: a fragment and a compute shader that read a never-written element of a private array end, their scratch arrays initialized"
}

# check_vksparse_host: build smoke/vksparse.c for the host and run it on the
# bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a compute shader that reads a sparse image in
# a branch and uses the texel and the residency code after it compiles and
# gives both, for a tile with memory and one without, on a device with
# nullDescriptor and on one without. With it on, KosmicKrisp puts every read
# into a branch of its own, and it wrote MSL that Metal rejects for that, so
# the pipeline was not created (#439). The program binds the memory of two
# storage images and a buffer in one call, whose fence has to signal within 3
# seconds: Metal stalls for 4 when KosmicKrisp maps them in the wrong order,
# and the program exits with 2. The shader also reads a small image: on an M5
# Max with macOS 27.3, Metal ended residency reads of such an image with a
# timeout until KosmicKrisp gave its texture spare layers (#463). It also reads
# a small level of narrow, tall images, which Metal keeps only in a texture
# with shader write usage (#483), and 0 from such a level without memory right
# after a copy to it. A clean run takes well under a second; the program's
# watchdog ends a run after 5 seconds, so the limit is a second above it.
# Skipped like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vksparse_host() {
    local log="$TMP_DIR/vksparse.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host sparse read check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vksparse.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vksparse" "$REPO_DIR/smoke/vksparse.c"
    echo "  Running the host sparse read check on lib/external/libvulkan.1.dylib..."
    run_limited 6 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vksparse" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 0 ]; then
        echo "    KosmicKrisp: a shader uses the texel and the residency code of a sparse read after the branch that made it, of a small sparse image, and of a small level of narrow, tall ones, and 0 from that level without memory"
        return 0
    elif [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vksparse.c did not exit within 6 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: the bundle's KosmicKrisp refused a shader with sparse reads, gave it a wrong texel or residency code, or did not finish it"
    else
        echo "Error: smoke/vksparse.c could not run on the bundle's KosmicKrisp (status $RUN_STATUS): a failed setup, submit or wait, or its watchdog. A failed wait for the bind means that the driver maps sparse images and buffers in an order that stalls Metal for 4 seconds"
    fi
    cat "$log"
    exit 1
}

# check_vksparsealias_host: build smoke/vksparsealias.c for the host and run it
# on the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless one of two sparse images on the same memory
# reads what a render pass or a copy wrote through the other. On an M5 Max with
# macOS 27.3, Metal textures that share sparse pages do not read each other's
# optimized contents, which KosmicKrisp allowed for them (#463). A clean run
# takes well under a second; the program's alarm ends a run after 5 seconds
# with the status of the limit, which is a second above it. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_vksparsealias_host() {
    local log="$TMP_DIR/vksparsealias.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host sparse alias check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vksparsealias.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vksparsealias" "$REPO_DIR/smoke/vksparsealias.c"
    echo "  Running the host sparse alias check on lib/external/libvulkan.1.dylib..."
    run_limited 6 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vksparsealias" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 0 ]; then
        echo "    KosmicKrisp: a sparse image reads what a render pass and a copy wrote through another one on its memory"
        return 0
    elif [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vksparsealias.c did not finish in time"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: the bundle's KosmicKrisp read wrong texels through a sparse image whose memory was written through another one"
    else
        echo "Error: smoke/vksparsealias.c could not run on the bundle's KosmicKrisp, a failed setup, submit or wait included (status $RUN_STATUS)"
    fi
    cat "$log"
    exit 1
}

# check_vksparseunmap_host: build smoke/vksparseunmap.c for the host and run it
# on the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless tiles of a sparse buffer and of a sparse storage
# image read 0 and take no writes in a dispatch that waits for the
# vkQueueBindSparse that unmapped them, with nothing mapped after them. Metal
# can apply such unmaps too late (#511). Without other GPU work only the reads
# of the buffer show that KosmicKrisp's workaround is missing: the image, the
# only one that can take a write, hardly ever fails then. So after a change to
# the driver's sparse binds run the program beside such work too. A clean run
# takes one to two seconds; the program's alarm ends a run after 10 seconds with
# the status of the limit, which is a second above it. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_vksparseunmap_host() {
    local log="$TMP_DIR/vksparseunmap.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host sparse unmap check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vksparseunmap.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vksparseunmap" "$REPO_DIR/smoke/vksparseunmap.c"
    echo "  Running the host sparse unmap check on lib/external/libvulkan.1.dylib..."
    run_limited 11 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vksparseunmap" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 0 ]; then
        echo "    KosmicKrisp: sparse tiles that were unmapped last read 0 and take no writes"
        return 0
    elif [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vksparseunmap.c did not finish in time"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: a shader on the bundle's KosmicKrisp read or wrote the memory of sparse tiles that were unmapped before it"
    else
        echo "Error: smoke/vksparseunmap.c could not run on the bundle's KosmicKrisp, a failed setup, submit or wait included (status $RUN_STATUS)"
    fi
    cat "$log"
    exit 1
}

# check_vkupdate_host: build smoke/vkupdate.c for the host and run it on the
# bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a compute dispatch reads what the
# vkCmdUpdateBuffer before it wrote, with a barrier from the COPY stage
# between them, in each of the 5000 submits of four processes. vkd3d-proton
# synchronizes the command so, and its shader that gathers occlusion query
# results looped forever when it ran first (#392). A clean run takes about
# two seconds; the limit is a little above the program's own watchdog.
# Skipped like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkupdate_host() {
    local log="$TMP_DIR/vkupdate.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host vkCmdUpdateBuffer check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkupdate.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkupdate" "$REPO_DIR/smoke/vkupdate.c"
    echo "  Running the host vkCmdUpdateBuffer check on lib/external/libvulkan.1.dylib..."
    run_limited 17 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkupdate" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkupdate.c did not exit within 17 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: on the bundle's KosmicKrisp a compute dispatch ran before the vkCmdUpdateBuffer that a COPY barrier puts before it"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkupdate.c could not run its submits on the bundle's KosmicKrisp, a missing feature, a failed setup or submit, a dispatch without a result, a wrong result or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: compute dispatches wait for a vkCmdUpdateBuffer behind a COPY barrier"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_vkoffset_host: build smoke/vkoffset.c for the host and run its plain,
# robust and texel cases on the bundle's lib/external/libvulkan.1.dylib as
# check_vkalias_host runs smoke/vkalias.c, each in a process of its own.
# Exit unless compute shaders read a constant table and a storage buffer,
# write and count in one, and count in and read one through its address, at
# the right place with an index that a selection with a subtraction on one
# side computes. Metal's compiler keeps the bits the scaling of such an index
# drops when it widens the offset into an address, and vkd3d-proton's GDeflate
# shader never ended on the zeros it read there (#441). The robust case also
# loads a coherent vector whose later components pass 4 GiB, which has to give
# 0 (#170). And unless accesses to a texel buffer out of its view's bounds do
# nothing and read 0, wherever the view starts (#507). A case takes well under a
# second; the program's watchdog ends it 7 s after the start, and each limit is
# 2 s above that. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkoffset_host() {
    local log case
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host shader offset check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkoffset.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkoffset" "$REPO_DIR/smoke/vkoffset.c"
    echo "  Running the host shader offset check on lib/external/libvulkan.1.dylib..."
    for case in plain robust texel; do
        log="$TMP_DIR/vkoffset-$case.log"
        run_limited 9 "$log" "${HOST_ENV[@]}" \
            "$TMP_DIR/vkoffset" "$EXT_DIR/libvulkan.1.dylib" "$case"
        if [ "$RUN_STATUS" -eq 0 ]; then
            continue
        elif [ "$RUN_STATUS" -eq 142 ]; then
            echo "Error: smoke/vkoffset.c $case did not exit within 9 seconds"
        elif [ "$RUN_STATUS" -eq 1 ]; then
            echo "Error: on the bundle's KosmicKrisp the compute shader of smoke/vkoffset.c $case did not end within 5 s"
        elif [ "$RUN_STATUS" -eq 3 ] && [ "$case" = texel ]; then
            echo "Error: on the bundle's KosmicKrisp a compute shader reached texels out of its view's bounds, or not those in it (smoke/vkoffset.c $case)"
        elif [ "$RUN_STATUS" -eq 3 ]; then
            echo "Error: on the bundle's KosmicKrisp a compute shader accessed memory at a wrong place, with an index from a selection with a subtraction or past 4 GiB (smoke/vkoffset.c $case)"
        else
            echo "Error: smoke/vkoffset.c could not run its $case case on the bundle's KosmicKrisp, a missing feature, a failed setup or submit or its watchdog included (status $RUN_STATUS)"
        fi
        cat "$log"
        exit 1
    done
    echo "    KosmicKrisp: loads, stores and atomics with an index from a selection with a subtraction access the right place, with and without robustness, and texel buffer accesses stay in their view"
}

# check_vknest_host: build smoke/vknest.c for the host and run it on the
# bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless two compute shaders with 300 nested ifs, one
# with a loop around them and one between them, get a pipeline and write the
# values computed on the CPU. Metal's compiler rejects more than 256 nested
# braces, which KosmicKrisp used to write for them (#476). The program's
# watchdog ends it 20 s after the start, and the limit is 2 s above that.
# Skipped like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vknest_host() {
    local log="$TMP_DIR/vknest.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host shader nesting check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vknest.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vknest" "$REPO_DIR/smoke/vknest.c"
    echo "  Running the host shader nesting check on lib/external/libvulkan.1.dylib..."
    run_limited 22 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vknest" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 0 ]; then
        echo "    KosmicKrisp: compute shaders with 300 nested ifs, with and without loops, get a pipeline and compute the right values"
        return 0
    elif [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vknest.c did not exit within 22 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: on the bundle's KosmicKrisp a compute shader of smoke/vknest.c did not end within 5 s"
    elif [ "$RUN_STATUS" -eq 3 ]; then
        echo "Error: on the bundle's KosmicKrisp a compute shader with 300 nested ifs got no pipeline or wrote a wrong value (smoke/vknest.c)"
    else
        echo "Error: smoke/vknest.c could not run on the bundle's KosmicKrisp, a failed setup or submit or its watchdog included (status $RUN_STATUS)"
    fi
    cat "$log"
    exit 1
}

# check_vkretry_host: build smoke/vkretry.m for the host and run it on the
# bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless KosmicKrisp tries a compile once more, alone,
# after Metal's compiler service was interrupted. Without that, a shader that
# crashes the service fails pipelines of other shaders too (#450). The program
# makes up the interruptions, so no shader crashes the service. A clean run
# takes less than a second, its watchdog ends it after 8. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkretry_host() {
    local log="$TMP_DIR/vkretry.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host compile retry check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkretry.m; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -fobjc-arc -O2 -Wno-unguarded-availability-new -I "$headers" -framework Foundation \
        -framework Metal -o "$TMP_DIR/vkretry" "$REPO_DIR/smoke/vkretry.m"
    echo "  Running the host compile retry check on lib/external/libvulkan.1.dylib..."
    run_limited 10 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkretry" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 0 ]; then
        echo "    KosmicKrisp: a compile that another shader interrupted gets one more try while no other compile runs"
        return 0
    elif [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkretry.m did not exit within 10 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: the bundle's KosmicKrisp does not handle an interrupted compile as smoke/vkretry.m expects"
    else
        echo "Error: smoke/vkretry.m could not run on the bundle's KosmicKrisp, its watchdog included (status $RUN_STATUS)"
    fi
    cat "$log"
    exit 1
}

# check_vkpostpone_host: build smoke/vkpostpone.m for the host and run it on the
# bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless the pipelines that a command buffer creates and
# uses one after the other compile at the same time, and the results stay those
# of the recorded order. Otherwise OpenGL games wait for one pipeline after the
# other when a level appears (#725). The program counts the compiles of its own
# pipelines and holds them itself, so only a Mac that needs more than 20 seconds
# for the first four gives another result. A clean run takes about a second, a
# driver that waits in each draw about 20, its watchdog ends it after 50. Skipped
# like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkpostpone_host() {
    local log="$TMP_DIR/vkpostpone.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of compiles side by side: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkpostpone.m; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -fobjc-arc -O2 -Wno-unguarded-availability-new -I "$headers" -framework Foundation \
        -framework Metal -o "$TMP_DIR/vkpostpone" "$REPO_DIR/smoke/vkpostpone.m"
    echo "  Running the host check of compiles side by side on lib/external/libvulkan.1.dylib..."
    run_limited 60 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkpostpone" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 0 ]; then
        echo "    KosmicKrisp: pipelines that are used right after their creation compile side by side"
        return 0
    elif [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkpostpone.m did not exit within 60 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: the bundle's KosmicKrisp does not compile pipelines side by side as smoke/vkpostpone.m expects"
    else
        echo "Error: smoke/vkpostpone.m could not run on the bundle's KosmicKrisp, its watchdog included (status $RUN_STATUS)"
    fi
    cat "$log"
    exit 1
}

# check_vkdeadelse_host: build smoke/vkdeadelse.c for the host and run it on
# the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a compute shader gets a pipeline and writes the
# right values that tests a state for each of its three values in nested ifs
# and has code behind the last else. Metal's compiler crashes on such a branch,
# so KosmicKrisp has to leave it out (#450). Without that the check fails and
# leaves a crash report of MTLCompilerService. A clean run takes less than a
# second, and the limit is 2 s above the program's own watchdog. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkdeadelse_host() {
    local log="$TMP_DIR/vkdeadelse.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host dead branch check: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkdeadelse.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkdeadelse" "$REPO_DIR/smoke/vkdeadelse.c"
    echo "  Running the host dead branch check on lib/external/libvulkan.1.dylib..."
    run_limited 9 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkdeadelse" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 0 ]; then
        echo "    KosmicKrisp: a compute shader with a branch that never runs gets a pipeline and computes the right values"
        return 0
    elif [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkdeadelse.c did not exit within 9 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: on the bundle's KosmicKrisp the compute shader of smoke/vkdeadelse.c did not end within 5 s"
    elif [ "$RUN_STATUS" -eq 3 ]; then
        echo "Error: on the bundle's KosmicKrisp a compute shader with a branch that never runs got no pipeline or wrote a wrong value (smoke/vkdeadelse.c)"
    else
        echo "Error: smoke/vkdeadelse.c could not run on the bundle's KosmicKrisp, a failed setup or submit or its watchdog included (status $RUN_STATUS)"
    fi
    cat "$log"
    exit 1
}

# check_vkstoreorder_host: build smoke/vkstoreorder.c for the host and run it
# on the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless the last of a shader invocation's stores to a
# texel stays, in compute, fragment, vertex and tessellation evaluation shaders
# and in images of four formats the shader only writes, one of them also through
# a second view, in an image it also reads, and in texel buffers, and unless a
# read after a store gets its value. Metal can keep the first of two such
# stores, and a read can miss one, unless a texture fence is between them, which
# KosmicKrisp puts there (#417, #491, #504). In a loop of a vertex function that
# stores one value no fence may be, as a long one would lose the device (#498),
# but one has to be where two turns store to one texel of an image it reads. Metal
# kept the order of one of the cases without a fence too, and in other programs
# that of texel buffers unless another process kept the GPU busy, so for those
# the program also counts the fences in the MSL that KosmicKrisp writes into
# MESA_LOG_FILE, with its shader cache off, as a cached shader has no MSL text.
# The program's watchdog ends it 20 s after the start, and the limit is 2 s
# above that.
# Skipped like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkstoreorder_host() {
    local log="$TMP_DIR/vkstoreorder.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of the order of image stores: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkstoreorder.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkstoreorder" "$REPO_DIR/smoke/vkstoreorder.c"
    echo "  Running the host check of the order of image stores on lib/external/libvulkan.1.dylib..."
    run_limited 22 "$log" "${HOST_ENV[@]}" \
        MESA_KK_DEBUG=msl MESA_LOG_FILE="$TMP_DIR/vkstoreorder-msl.log" \
        "$TMP_DIR/vkstoreorder" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkstoreorder.c did not exit within 22 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: on the bundle's KosmicKrisp a texel kept the first of two stores of one invocation, a read missed a store, no texture fence follows a store that another one follows, one is in a vertex function's loop of stores, or a blit gave wrong texels (smoke/vkstoreorder.c)"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkstoreorder.c could not run a case on the bundle's KosmicKrisp, a missing feature, no MSL in MESA_LOG_FILE, a failed setup, submit or wait or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: the last of a shader invocation's stores to a texel stays, in every stage it runs"
        return 0
    fi
    cat "$log"
    grep -sE '^MESA[^ ]*: (error|warning):' "$TMP_DIR/vkstoreorder-msl.log" || true
    exit 1
}

# disk_cache_stats <log> <hits> <misses>: succeed when the last statistics of
# Mesa's disk cache in <log>, which it prints with
# MESA_SHADER_CACHE_SHOW_STATS=1 as a program destroys its Vulkan instance,
# have as many hits and misses as the two say: "none" or "some".
disk_cache_stats() {
    local none=0 some='[1-9][0-9]*'
    grep 'disk shader cache:' "$1" | tail -n 1 |
        grep -E "hits = ${!2}, misses = ${!3}[^0-9]*\$" >/dev/null
}

# check_disk_cache_host: run the vkstoreorder that check_vkstoreorder_host
# built four times on one new directory for Mesa's disk cache. Exit unless
# each run draws, computes and blits right and gets no shader from the cache
# but the last, which is like the first and gets all of them there. The two
# between them have a driver option set differently, all of which are in the
# key, and a device with robustBufferAccess2, which the driver lowers its own
# blit shaders with too. Without the disk cache every start of a game
# translated all its shaders to MSL again. The entries have to be in
# mach9_shader_cache, which no other Mesa of the user writes to and evicts
# from. Then exit unless vkclipcache, which check_vkclipcache_host built,
# loads cache data that another process of it saved without an entry in a new
# directory: the application keeps that data, and programs load it at each
# start or, as Vulkan's conformance tests, for each pipeline. Skipped like
# check_vkalias_host on a Mac without a Metal 4 GPU.
check_disk_cache_host() {
    local dir="$TMP_DIR/mesa-cache-host" run log hits misses option mode entries
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of Mesa's disk cache: it needs a KosmicKrisp device."
        return 0
    fi
    echo "  Running the host check of Mesa's disk cache on lib/external/libvulkan.1.dylib..."
    for run in first option robust last; do
        log="$TMP_DIR/vkstoreorder-$run.log"
        hits=none misses=some option=false mode=cache
        case "$run" in
            option) option=true ;;
            robust) mode=robust ;;
            last) hits=some misses=none ;;
        esac
        run_limited 22 "$log" "${HOST_ENV[@]}" MESA_SHADER_CACHE_DISABLE=false \
            MESA_SHADER_CACHE_DIR="$dir" MESA_SHADER_CACHE_SHOW_STATS=1 \
            vs_position_always_invariant="$option" \
            "$TMP_DIR/vkstoreorder" "$EXT_DIR/libvulkan.1.dylib" "$mode"
        if [ "$RUN_STATUS" -ne 0 ]; then
            echo "Error: the $run run of smoke/vkstoreorder.c on one disk cache failed (status $RUN_STATUS)"
        elif ! disk_cache_stats "$log" "$hits" "$misses"; then
            echo "Error: the $run run of smoke/vkstoreorder.c on one disk cache did not have $hits hits and $misses misses"
        elif [ "$(ls "$dir")" != mach9_shader_cache ]; then
            echo "Error: Mesa's disk cache is not in mach9_shader_cache alone: $(ls "$dir")"
        else
            continue
        fi
        cat "$log"
        exit 1
    done
    dir="$TMP_DIR/mesa-cache-load"
    log="$TMP_DIR/vkclipcache-load.log"
    for run in save load; do
        run_limited 6 "$log" "${HOST_ENV[@]}" MESA_SHADER_CACHE_DISABLE=false \
            MESA_SHADER_CACHE_DIR="$TMP_DIR/mesa-cache-$run" \
            "$TMP_DIR/vkclipcache" "$EXT_DIR/libvulkan.1.dylib" "$run" "$TMP_DIR/vkclipcache.data"
        if [ "$RUN_STATUS" -ne 0 ]; then
            echo "Error: smoke/vkclipcache.c could not $run pipeline cache data (status $RUN_STATUS)"
            cat "$log"
            exit 1
        fi
    done
    if [ ! -d "$dir/mach9_shader_cache" ]; then
        echo "Error: KosmicKrisp made no disk cache for smoke/vkclipcache.c in $dir"
        exit 1
    fi
    entries=$(find "$dir/mach9_shader_cache" -type f ! -name index ! -name marker)
    if [ -n "$entries" ]; then
        echo "Error: KosmicKrisp put pipeline cache data that a program loaded into its disk cache: $entries"
        exit 1
    fi
    echo "    KosmicKrisp: a second process gets every shader from the disk cache, and none with another driver option or device robustness, and loaded pipeline cache data stays out of it"
}

# check_vkbitcount_host: build smoke/vkbitcount.c for the host and run it on
# the bundle's lib/external/libvulkan.1.dylib as check_vkalias_host runs
# smoke/vkalias.c. Exit unless a compute shader counts the bits and finds the
# highest one of sign-extended 16-bit values and of masks of all ones or
# zeros. Metal's compiler counts only the low 16 bits of a value it knows to
# be sign-extended, so KosmicKrisp counts the reversed bits (#544). The
# program's watchdog ends it 7 s after the start, and the limit is 2 s above
# that. Skipped like check_vkalias_host on a Mac without a Metal 4 GPU.
check_vkbitcount_host() {
    local log="$TMP_DIR/vkbitcount.log"
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the host check of bit counts: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/vkbitcount.c; bin/build-mesa.sh installs them"
        exit 1
    fi
    xcrun clang -std=c11 -O2 -I "$headers" -o "$TMP_DIR/vkbitcount" "$REPO_DIR/smoke/vkbitcount.c"
    echo "  Running the host check of bit counts on lib/external/libvulkan.1.dylib..."
    run_limited 9 "$log" "${HOST_ENV[@]}" \
        "$TMP_DIR/vkbitcount" "$EXT_DIR/libvulkan.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/vkbitcount.c did not exit within 9 seconds"
    elif [ "$RUN_STATUS" -eq 1 ]; then
        echo "Error: on the bundle's KosmicKrisp the compute shader of smoke/vkbitcount.c did not end within 5 s"
    elif [ "$RUN_STATUS" -eq 3 ]; then
        echo "Error: on the bundle's KosmicKrisp a compute shader counted the bits of a sign-extended value or a mask wrong"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/vkbitcount.c could not run on the bundle's KosmicKrisp, a missing feature, a failed setup or submit or its watchdog included (status $RUN_STATUS)"
    else
        echo "    KosmicKrisp: the bits of sign-extended 16-bit values and of masks are counted right"
        return 0
    fi
    cat "$log"
    exit 1
}

# check_gl_host <program> <what> [validation]: build smoke/<program>.c for the
# host and run it on the bundle's lib/external/libEGL.1.dylib, as
# check_egl_host runs smoke/egl.c. Exit unless it reports no wrong value.
# glpbo.c checks float and signed normalized texels moved through pixel
# buffer objects, which Mesa's state tracker copies as unsigned integers;
# glstats.c checks statistics queries that are active together, which Zink
# counts with one Vulkan query, and occlusion queries over many frames with
# query objects that are not begun again, which must not keep KosmicKrisp's
# occlusion query slots from being used again, more query objects alive at
# once than KosmicKrisp allows memory allocations, whose query buffers have
# to share allocations, and more occlusion queries alive at once than
# KosmicKrisp has slots for, which past the last slot have to report visible
# instead of crashing Zink. gldrawvariant.c draws one program over many
# frames with color writes off, and one with glPointSize and no points, so
# Zink compiles their draw variants in the background, which on KosmicKrisp,
# without VK_EXT_graphics_pipeline_library, must not create a pipeline
# library. With validation, the run is under Khronos' validation layers
# (check_validation_layers_build), and it also has to load them and get no
# validation error from them: no "Validation Error" line and no VUID. Zink's
# own blit and clear shaders draw with outputs no attachment takes, which the
# layers report as warnings without a VUID, so warnings do not count. The
# limit is about 3 times the slowest clean run, glstats.c's 19 s on an Apple
# M5 Max.
check_gl_host() {
    local log="$TMP_DIR/$1${3:+-$3}.log"
    local layers=()
    if [ "${3:-}" = validation ]; then
        # An empty settings file, so that no vk_layer_settings.txt in the
        # working directory can send the messages elsewhere: the layers then
        # print every error on the standard output.
        : > "$TMP_DIR/vk_layer_settings.txt"
        layers=(VK_LAYER_PATH="$VVL_LAYER_DIR" VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
                VK_LAYER_SETTINGS_PATH="$TMP_DIR/vk_layer_settings.txt" VK_LOADER_DEBUG=layer)
    fi
    xcrun clang -O2 -o "$TMP_DIR/$1" "$REPO_DIR/smoke/$1.c"
    run_limited 60 "$log" "${HOST_ENV[@]}" \
        "${layers[@]}" "$TMP_DIR/$1" "$EXT_DIR/libEGL.1.dylib"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/$1.c did not exit within 60 seconds"
        cat "$log"
        exit 1
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/$1.c failed on the bundle's EGL (status $RUN_STATUS)"
        cat "$log"
        exit 1
    fi
    if [ "${3:-}" = validation ]; then
        if ! grep -qF 'Insert instance layer "VK_LAYER_KHRONOS_validation"' "$log"; then
            echo "Error: smoke/$1.c ran without the validation layers of $VVL_LAYER_DIR"
            cat "$log"
            exit 1
        fi
        # Any line naming a VUID counts as well, so a changed heading in a
        # new release of the layers cannot hide an error.
        if grep -qE '^Validation Error:|VUID-' "$log"; then
            echo "Error: smoke/$1.c got validation errors:"
            grep -E -A 3 '^Validation Error:|VUID-' "$log"
            exit 1
        fi
    fi
    echo "    Zink: $2"
}

# check_gl_cache_host: start the gldrawvariant that check_gl_host built twice
# on one new directory for Mesa's disk cache, with its case of one draw. Exit
# unless it draws right and KosmicKrisp translates shaders in the first start
# and none in the second. MESA_SPIRV_DUMP_PATH writes a file for each shader
# that KosmicKrisp translates because its cache does not have it. The second
# start takes the program from the disk cache of Mesa's state tracker, and
# Zink has to make the same SPIR-V of it as of the GLSL.
check_gl_cache_host() {
    local dir="$TMP_DIR/mesa-cache-gl" run log dump count
    for run in first second; do
        log="$TMP_DIR/gldrawvariant-$run.log"
        dump="$dir-$run"
        mkdir "$dump"
        run_limited 10 "$log" "${HOST_ENV[@]}" MESA_SHADER_CACHE_DISABLE=false \
            MESA_SHADER_CACHE_DIR="$dir" MESA_SPIRV_DUMP_PATH="$dump" \
            "$TMP_DIR/gldrawvariant" "$EXT_DIR/libEGL.1.dylib" once
        count=$(find "$dump" -type f | wc -l | tr -d ' ')
        if [ "$RUN_STATUS" -ne 0 ]; then
            echo "Error: the $run start of smoke/gldrawvariant.c on one disk cache failed (status $RUN_STATUS)"
        elif [ "$run" = first ] && [ "$count" -eq 0 ]; then
            echo "Error: KosmicKrisp translated no shader in the first start of smoke/gldrawvariant.c on a new disk cache"
        elif [ "$run" = second ] && [ "$count" -ne 0 ]; then
            echo "Error: KosmicKrisp translated $count shaders again in the second start of smoke/gldrawvariant.c on one disk cache"
        else
            continue
        fi
        cat "$log"
        exit 1
    done
    echo "    Zink: the second start of a program translates no shader again"
}

# The GStreamer elements the host check and Wine need: what winegstreamer
# creates by name (capsfilter, decodebin, audioconvert, audioresample,
# videoconvert, deinterlace, videoflip), the demuxers of ASF and MP4, the
# H.264 parser, and gst-libav's decoders of WMAv2 and H.264.
GST_SMOKE_ELEMENTS="capsfilter decodebin audioconvert audioresample videoconvert deinterlace
videoflip asfdemux qtdemux h264parse avdec_wmav2 avdec_h264"

# check_gst_host: build smoke/gst.c for the host and run it on the bundle's
# lib/external/$GST_LIBGSTREAMER, outside Wine, with nothing in its
# environment but what ntdll sets for GStreamer: GST_PLUGIN_SYSTEM_PATH_1_0
# naming lib/external/gstreamer-1.0, and GST_REGISTRY_1_0, here a file in
# TMP_DIR. Exit unless GStreamer initialized without a scanner process,
# wrote that registry, registered and loaded every plugin of
# lib/external/gstreamer-1.0 (a plugin whose initialization fails is left
# out), created every element of GST_SMOKE_ELEMENTS, and loaded GStreamer,
# glib and FFmpeg, gst-libav included, from lib/external and from nowhere
# else. GST_LIBGSTREAMER comes from check_gstreamer_build.
check_gst_host() {
    local log="$TMP_DIR/gst.log" registry="$TMP_DIR/gst-registry.bin" e f want ext_real
    xcrun clang -O2 -o "$TMP_DIR/gst" "$REPO_DIR/smoke/gst.c"
    echo "  Running the host GStreamer check on lib/external/$GST_LIBGSTREAMER..."
    # shellcheck disable=SC2086 # one word per element
    run_limited 60 "$log" env -i PATH=/usr/bin:/bin GST_PLUGIN_SYSTEM_PATH_1_0="$EXT_DIR/gstreamer-1.0" \
        GST_REGISTRY_1_0="$registry" \
        "$TMP_DIR/gst" "$EXT_DIR/$GST_LIBGSTREAMER" $GST_SMOKE_ELEMENTS
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: smoke/gst.c did not exit within 60 seconds"
        cat "$log"
        exit 1
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: smoke/gst.c failed on the bundle's GStreamer (status $RUN_STATUS)"
        cat "$log"
        exit 1
    fi
    for f in "$EXT_DIR"/gstreamer-1.0/*.dylib; do
        if ! grep -qxF "gst: registered $(basename "$f")" "$log"; then
            echo "Error: GStreamer did not register and load the plugin $(basename "$f")"
            cat "$log"
            exit 1
        fi
    done
    for e in $GST_SMOKE_ELEMENTS; do
        if ! grep -qxF "gst: created $e" "$log"; then
            echo "Error: smoke/gst.c did not create the element $e"
            cat "$log"
            exit 1
        fi
    done
    # dyld names a library by its real path, as in check_egl_host.
    ext_real=$(cd "$EXT_DIR" && pwd -P)
    for want in "$GST_LIBGSTREAMER" gstreamer-1.0/libgstlibav.dylib; do
        if ! grep -qxF "gst: loaded $ext_real/$want" "$log"; then
            echo "Error: smoke/gst.c did not load lib/external/$want"
            cat "$log"
            exit 1
        fi
    done
    if grep "^gst: loaded " "$log" | grep -vF "gst: loaded $ext_real/" >/dev/null; then
        echo "Error: smoke/gst.c loaded a GStreamer, glib or FFmpeg library from outside the bundle"
        cat "$log"
        exit 1
    fi
    if [ ! -s "$registry" ]; then
        echo "Error: GStreamer wrote no registry to GST_REGISTRY_1_0 ($registry)"
        cat "$log"
        exit 1
    fi
    echo "    $(grep -m 1 "^gst: GStreamer" "$log" | sed 's/^gst: //'), $(grep -c "^gst: registered " "$log") plugins registered,"
    echo "    $(grep -c "^gst: loaded " "$log") libraries and plugins from lib/external, creates: $(tr '\n' ' ' <<< "$GST_SMOKE_ELEMENTS")"
}

# check_wmadec_runs <env-command>...: build smoke/wmadec.c for x86_64 and
# i686 and run it in the booted throwaway prefix, and exit unless each
# decodes its WMAv2 packets to PCM through the WMA decoder DMO, which is
# winegstreamer on the bundled GStreamer and gst-libav's avdec_wmav2, and
# winegstreamer did not report that GStreamer cannot decode WMA. The runs get
# an XDG_CACHE_HOME in TMP_DIR, so the GStreamer registry ntdll points
# GST_REGISTRY_1_0 at lands there instead of the caller's cache, and must be
# there afterwards: <env-command> drops the caller's GST_* variables, so only
# ntdll can have set it.
check_wmadec_runs() {
    local arch exe log want registry="$TMP_DIR/xdg-cache/gstreamer-1.0/registry.wine-aarch64.bin"
    for arch in x86_64 i686; do
        exe="$TMP_DIR/wmadec-$arch.exe"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/wmadec.c" -lole32
        time_mark "smoke: wmadec.exe $arch"
        echo "  Running wmadec.exe for $arch..."
        log="$TMP_DIR/wmadec-$arch.log"
        run_limited 120 "$log" "$@" XDG_CACHE_HOME="$TMP_DIR/xdg-cache" \
            WINEDEBUG=-all,err+winediag "$WINE_DIR/bin/wine" "$exe"
        smoke_check "wmadec.exe for $arch" 120 "$log"
        want="wine-build smoke test: $arch wmadec decoded "
        if ! grep -q "$want" "$log" || grep -qF "GStreamer doesn't support WMA decoding" "$log"; then
            echo "Error: wmadec.exe for $arch did not print '$want', or winegstreamer said that"
            echo "GStreamer cannot decode WMA"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "wine-build smoke test: $arch " "$log" | sed 's/^/    /'
    done
    if [ ! -s "$registry" ]; then
        echo "Error: the wmadec.exe runs left no GStreamer registry at $registry;"
        echo "ntdll did not point GST_REGISTRY_1_0 at XDG_CACHE_HOME"
        smoke_stop
        exit 1
    fi
    echo "    ntdll put GStreamer's registry under XDG_CACHE_HOME."
}

# check_fex_runs <env-command>...: build smoke/fex.c for x86_64 and i686 and run
# it in the booted throwaway prefix (run_fex), in FEX's default mode, with
# FEX_SMCCHECKS=full, under which FEX tracks writes to code another way, with
# FEX_X87REDUCEDPRECISION=0, which overrides compatdb's built-in rule for reduced
# precision x87, with WINENCPU=2 its case of the processor count, in a session
# that started without it, as one that starts with it passes also when FEX
# reports the session's count, with FEX_DISABLEL2CACHE=0, which is off by
# default, its case of threads that call code while it changes, five times, as a
# thread that found a block there kept the old one for good in 29 of 40 runs, and with
# FEX_DISKCACHE=1 its cases of pages that go away while code runs and of
# writes, also from another process, and protects that race a compile, as a hit
# reads the code a compile reads and loads a block instead, and the cache must
# not keep a block under code or a protection that changed while it compiled,
# once alone and once with
# FEX_SMCCHECKS=full, whose checks read the code once more and must not leave
# the cache a block that drops itself on every hit. The disk cache runs also
# take ss_selectors, whose x86_64 threads fill the heap through the cache's
# copies of their code before the next thread's GDT is allocated from it, and
# software_interrupts, whose INT 2Eh has the bytes of the one in FEX's own page
# for system calls, by which the cache finds code outside of images. The disk
# cache goes into the prefix, a new one for each of the two runs. Then the
# two architectures share one disk cache (check_fex_disk_cache_shared).
# <env-command> drops the caller's FEX_* variables, so each run gets the mode it
# names and only that run has it. A hang is how these cases usually fail, so the
# limits are lower than the 120 seconds of the other runs. The first three modes
# run all cases, which takes 10 to 24 seconds on a busy current Mac. 5 seconds of
# that are the fixed times of scan_memory, code_buffer_scan and many_functions.
# The rest took more than 20 seconds on a hosted runner for x86_64, where i686
# takes up to 1.8 times as long, and code_buffer_scan, on x86_64 only, goes on for
# up to 6 seconds more until it has seen enough buffers. The two FEX_DISKCACHE=1
# runs took up to 3.4 and 11.3 seconds on hosted runners, and
# cross_process_write_race races up to 2 seconds longer in them when no write
# landed in its first rounds, so their limits are about 3 times 5.4 and 13.3
# seconds.
check_fex_runs() {
    local arch
    for arch in x86_64 i686; do
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$TMP_DIR/fex-$arch.exe" "$REPO_DIR/smoke/fex.c" -lws2_32
        run_fex "$arch" "default mode" 90 "$@"
        run_fex "$arch" FEX_SMCCHECKS=full 90 "$@" FEX_SMCCHECKS=full
        run_fex "$arch" "full precision x87" 90 "$@" FEX_X87REDUCEDPRECISION=0
        run_fex "$arch" WINENCPU=2 16 "$@" WINENCPU=2 -- processor_count
        for _ in 1 2 3 4 5; do
            run_fex "$arch" FEX_DISABLEL2CACHE=0 30 "$@" FEX_DISABLEL2CACHE=0 -- kept_code_threads
        done
        rm -rf "$TMP_DIR"/prefix/drive_c/users/*/AppData/Local/fex-emu/DiskCache
        run_fex "$arch" FEX_DISKCACHE=1 16 "$@" FEX_DISKCACHE=1 \
            -- cross_process_protect decommit_race rwx_write_race cross_process_write_race rx_to_rwx_race \
            ss_selectors software_interrupts
        check_fex_disk_cache "$arch"
        rm -rf "$TMP_DIR"/prefix/drive_c/users/*/AppData/Local/fex-emu/DiskCache
        run_fex "$arch" "FEX_SMCCHECKS=full FEX_DISKCACHE=1" 40 "$@" FEX_SMCCHECKS=full FEX_DISKCACHE=1 \
            -- cross_process_protect decommit_race rwx_write_race cross_process_write_race rx_to_rwx_race \
            ss_selectors software_interrupts
        check_fex_disk_cache "$arch"
    done
    check_fex_disk_cache_shared "$@"
}

# check_fex_save_slots <pe>...: exit unless bin/check-save-slots.pl finds no
# function in the FEX DLLs <pe> that stores into the stack slot where its own
# prologue saved a callee-saved register, before restoring it: llvm-mingw
# does that in some preserve_all functions (FEX in maintenance.md). The DLLs
# must still have their COFF symbols, so this runs on FEX_DIST's copies,
# before Step 4e. Each DLL is checked in its own process, at the same time.
check_fex_save_slots() {
    local pe pids=() logs=() failed=0 i
    for pe in "$@"; do
        logs+=("$TMP_DIR/save-slots-${#logs[@]}.log")
        perl "$REPO_DIR/bin/check-save-slots.pl" "$MINGW_DIR/bin/llvm-objdump" "$pe" >"${logs[${#logs[@]}-1]}" 2>&1 &
        pids+=($!)
    done
    for i in "${!pids[@]}"; do
        wait "${pids[$i]}" || failed=1
        cat "${logs[$i]}"
    done
    if [ "$failed" -ne 0 ]; then
        exit 1
    fi
}

# check_fex_disk_cache <arch>: exit with the log unless the FEX_DISKCACHE=1 run
# of fex.exe for <arch> left a disk cache database in the prefix. FEX runs, and
# the cases pass, without its cache when DiskCache::Init cannot create the
# directory or open the database, or when it does not know the option.
# check_fex_runs deletes the cache before the run, so a database shows that this
# run opened one; a fresh one holds a metadata entry, so it is never empty.
check_fex_disk_cache() {
    local db
    db=$(find "$TMP_DIR/prefix/drive_c/users" -path '*/AppData/Local/fex-emu/DiskCache/*' \
        -name 'RWCacheDB_*.foz' -size +0 2>/dev/null | head -n 1)
    if [ -z "$db" ]; then
        echo "Error: fex.exe for $1 (FEX_DISKCACHE=1) left no disk cache database in the prefix,"
        echo "so FEX ran without its disk cache"
        cat "$TMP_DIR/fex-$1.log"
        smoke_stop
        exit 1
    fi
    echo "    FEX opened its disk cache: ${db#"$TMP_DIR/prefix/"}"
}

# fex_disk_cache_dbs: print the non-empty disk cache databases in the prefix,
# one per line, without their index files.
fex_disk_cache_dbs() {
    find "$TMP_DIR/prefix/drive_c/users" -path '*/AppData/Local/fex-emu/DiskCache/*' \
        -name 'RWCacheDB_*.foz' ! -name '*_idx.foz' -size +0 2>/dev/null | sort
}

# check_fex_disk_cache_shared <env-command>...: run fex.exe for x86_64 and then
# for i686 with FEX_DISKCACHE=1 on one new disk cache, and exit unless the i686
# run left the x86_64 run's database in place and opened its own in the same
# bucket directory. DiskCache::Init removes every bucket directory of the cache
# but its own, so two processes of one prefix that hash to different buckets
# delete each other's cache. The two databases have different names, as the
# process hash in the name differs between the architectures. The ARM64EC FEX
# turns AFP off, so the check fails on a FEX that hashes AFP per machine only
# on a host with FEAT_AFP; on one without, both processes have it off anyway.
# In the bundle step the runs took 0.1 and 0.3 seconds on a current Mac, and a
# hosted runner takes about 3 times as long for these programs, so the i686 run
# ends near 1 second there and the limit is 4 seconds.
check_fex_disk_cache_shared() {
    local x64 i686 bucket
    rm -rf "$TMP_DIR"/prefix/drive_c/users/*/AppData/Local/fex-emu/DiskCache
    run_fex x86_64 "FEX_DISKCACHE=1, before i686" 4 "$@" FEX_DISKCACHE=1 -- invalid_opcode
    x64=$(fex_disk_cache_dbs)
    if [ "$(grep -c . <<< "$x64")" -ne 1 ]; then
        echo "Error: fex.exe for x86_64 (FEX_DISKCACHE=1) left $(grep -c . <<< "$x64") disk cache databases"
        echo "in a new cache, not one"
        cat "$TMP_DIR/fex-x86_64.log"
        smoke_stop
        exit 1
    fi
    run_fex i686 "FEX_DISKCACHE=1, after x86_64" 4 "$@" FEX_DISKCACHE=1 -- invalid_opcode
    if [ ! -s "$x64" ]; then
        echo "Error: fex.exe for i686 (FEX_DISKCACHE=1) removed the disk cache database that"
        echo "x86_64 left at ${x64#"$TMP_DIR/prefix/"}: the two hash to different"
        echo "bucket directories, and DiskCache::Init removes every bucket but its own"
        fex_disk_cache_dbs | sed "s|^$TMP_DIR/prefix/|    left: |"
        smoke_stop
        exit 1
    fi
    i686=$(fex_disk_cache_dbs | grep -vxF "$x64" || true)
    if [ "$(grep -c . <<< "$i686")" -ne 1 ]; then
        echo "Error: fex.exe for i686 (FEX_DISKCACHE=1) left $(grep -c . <<< "$i686") disk cache databases"
        echo "beside the x86_64 one, not one"
        cat "$TMP_DIR/fex-i686.log"
        smoke_stop
        exit 1
    fi
    bucket=${x64%/*}
    if [ "${i686%/*}" != "$bucket" ]; then
        echo "Error: fex.exe for x86_64 and i686 (FEX_DISKCACHE=1) opened their disk caches in two"
        echo "bucket directories, ${x64#"$TMP_DIR/prefix/"} and ${i686#"$TMP_DIR/prefix/"}"
        smoke_stop
        exit 1
    fi
    echo "    x86_64 and i686 share the disk cache bucket ${bucket#"$TMP_DIR/prefix/"}:"
    echo "      ${x64##*/} (x86_64), ${i686##*/} (i686)"
}

# run_fex <arch> <mode> <seconds> <env-command>... [-- <case>...]: run fex.exe
# for <arch>, with the cases named after --, all without, and exit with the log
# unless it ended within <seconds> with every case passed. The program prints
# each case's name as it starts it, so the last of those is the case that hung
# or failed.
run_fex() {
    local arch="$1" mode="$2" secs="$3" log="$TMP_DIR/fex-$1.log" last want
    local cmd=()
    shift 3
    while [ $# -gt 0 ] && [ "$1" != -- ]; do
        cmd+=("$1")
        shift
    done
    if [ $# -gt 0 ]; then
        shift
    fi
    time_mark "smoke: fex.exe $arch ($mode)"
    echo "  Running fex.exe for $arch ($mode)..."
    run_limited "$secs" "$log" "${cmd[@]}" "$WINE_DIR/bin/wine" "$TMP_DIR/fex-$arch.exe" "$@"
    last=$(grep "wine-build smoke test: $arch case " "$log" | tail -n 1 | tr -d '\r' | sed 's/.* case //')
    smoke_check "fex.exe for $arch ($mode), in case '$last'," "$secs" "$log"
    want="wine-build smoke test: $arch FEX cases passed"
    if ! grep -q "$want" "$log"; then
        echo "Error: fex.exe for $arch ($mode) did not print '$want'"
        cat "$log"
        smoke_stop
        exit 1
    fi
    grep "$want" "$log" | sed 's/^/    /'
    # The race cases' counts, so that a passing run shows how often they raced,
    # and the times of the cost cases with their ratios
    grep -e "landed in the call" -e "ran inside a call" -e "began in the call" -e " ms.*: ratio " "$log" \
        | tr -d '\r' | sed 's/^/    /'
}

# check_exceptflags_runs <env-command>...: build smoke/exceptflags.c for x86_64
# and i686 and run it in the booted throwaway prefix. Exit with its log, which
# names each check that failed, unless it ended within 2 seconds with all of
# them passed. Clean runs took 0.02 seconds for x86_64 and 0.05 seconds for
# i686 on a current Mac with the wineserver already running, as here, and small
# programs take up to 4 times as long on a hosted runner. The alarm counts whole
# seconds from before the program's exec, so the limit is 2 seconds.
check_exceptflags_runs() {
    local arch log want
    for arch in x86_64 i686; do
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$TMP_DIR/exceptflags-$arch.exe" "$REPO_DIR/smoke/exceptflags.c"
        time_mark "smoke: exceptflags.exe $arch"
        echo "  Running exceptflags.exe for $arch..."
        log="$TMP_DIR/exceptflags-$arch.log"
        run_limited 2 "$log" "$@" "$WINE_DIR/bin/wine" "$TMP_DIR/exceptflags-$arch.exe"
        smoke_check "exceptflags.exe for $arch" 2 "$log"
        want="wine-build smoke test: $arch exception flags kept"
        if ! grep -q "$want" "$log"; then
            echo "Error: exceptflags.exe for $arch did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "$want" "$log" | sed 's/^/    /'
    done
}

# check_emureturn_runs <env-command>...: build smoke/emureturn.c for x86_64 and
# run it in the booted throwaway prefix, and exit with the log unless system
# calls returned to x64 code with the right registers, also while other threads
# suspend, redirect or terminate the thread, and with the results of Windows on
# a stack that can't be written (smoke/emureturn.c says how). It suspends
# threads for 3 seconds, on a busy machine for up to 20, and then passes also
# when a part of that did not come, which it says. A clean run took up to 6
# seconds on a current Mac.
# The program gives up on each thing it waits for after 5 or 10 seconds. A run
# in which every stack that can't be written hangs took 35 seconds, and a hosted
# runner takes up to 5 times as long.
check_emureturn_runs() {
    local log="$TMP_DIR/emureturn.log" want="wine-build smoke test: x86_64 emureturn cases passed"
    "$MINGW_DIR/bin/x86_64-w64-mingw32-clang" -O2 -o "$TMP_DIR/emureturn.exe" "$REPO_DIR/smoke/emureturn.c"
    time_mark "smoke: emureturn.exe"
    echo "  Running emureturn.exe..."
    run_limited 180 "$log" "$@" "$WINE_DIR/bin/wine" "$TMP_DIR/emureturn.exe"
    smoke_check "emureturn.exe" 180 "$log"
    if ! grep -q "$want" "$log"; then
        echo "Error: emureturn.exe did not print '$want'"
        cat "$log"
        smoke_stop
        exit 1
    fi
    grep -e "$want" -e "emureturn suspended threads" -e "emureturn: no " "$log" | tr -d '\r' | sed 's/^/    /'
}

# check_attach_runs <env-command>...: build smoke/attach.c for aarch64, i686
# and x86_64 and run it as a debugger in the booted throwaway prefix
# (run_attach), each pair once continuing the break-in and once passing it on
# to the target. The second run puts an exception on a thread FEX never ran
# through FEX's exception hook. The aarch64 program, a debugger like the
# bundle's winedbg, runs on the i686 and the x86_64 one. The x86_64 program
# runs on the i686 one: an x86_64 debugger is an ARM64EC process, whose
# DbgUiRemoteBreakin the 64-bit side of the target cannot run either, and
# which names it by another address than the aarch64 debugger does. Last, the
# aarch64 program starts a thread at a 64-bit address in the i686 one without
# attaching (run_remote_thread).
check_attach_runs() {
    local arch
    for arch in aarch64 i686 x86_64; do
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$TMP_DIR/attach-$arch.exe" "$REPO_DIR/smoke/attach.c"
    done
    for arch in i686 x86_64; do
        run_attach continue continued aarch64 "$arch" "$@"
        run_attach pass "passed on" aarch64 "$arch" "$@"
    done
    run_attach continue continued x86_64 i686 "$@"
    run_attach pass "passed on" x86_64 i686 "$@"
    run_remote_thread "$@"
}

# run_remote_thread <env-command>...: run the aarch64 attach.exe in thread mode
# on the i686 one, and exit with the log unless the thread it started in the
# i686 process at its own RtlExitUserThread exited with its code and the
# process kept running and exited with 0 (smoke/attach.c says how). The
# program's waits and the limit are those of run_attach.
run_remote_thread() {
    local log="$TMP_DIR/attach-aarch64-i686-thread.log" target want
    target="Z:$(tr / '\\' <<< "$TMP_DIR/attach-i686.exe")"
    time_mark "smoke: attach.exe thread on i686"
    echo "  Starting a thread of the aarch64 attach.exe in the i686 one..."
    run_limited 10 "$log" "$@" "$WINE_DIR/bin/wine" "$TMP_DIR/attach-aarch64.exe" thread "$target"
    smoke_check "attach.exe for aarch64 starting a thread in the i686 process" 10 "$log"
    want="wine-build smoke test: aarch64 ran a thread at "
    if ! grep -q "$want.* in the i686 process" "$log"; then
        echo "Error: attach.exe for aarch64 did not print '$want<address> in the i686 process'"
        cat "$log"
        smoke_stop
        exit 1
    fi
    grep "$want" "$log" | sed 's/^/    /'
}

# run_attach <mode> <verb> <debugger> <arch> <env-command>...: run the
# attach.exe built for <debugger> in <mode> on the one built for <arch>, and
# exit with the log unless it attached to the running process, found it
# running as <arch>, got the break-in, saw the break-in thread exit with no
# other exception and detached without killing the process, and printed
# <verb> in its line (smoke/attach.c says how). The program's own waits of 5
# seconds end a failure, and it fails at the first unexpected exception, so
# the limit only catches a hang of Wine itself. A clean run takes about 0.1
# seconds.
run_attach() {
    local mode="$1" verb="$2" debugger="$3" arch="$4" log="$TMP_DIR/attach-$3-$4-$1.log" target want
    shift 4
    target="Z:$(tr / '\\' <<< "$TMP_DIR/attach-$arch.exe")"
    time_mark "smoke: attach.exe $debugger on $arch ($mode)"
    echo "  Attaching the $debugger attach.exe to the $arch one ($mode)..."
    run_limited 10 "$log" "$@" "$WINE_DIR/bin/wine" "$TMP_DIR/attach-$debugger.exe" "$mode" "$target"
    smoke_check "attach.exe for $debugger on the $arch process ($mode)" 10 "$log"
    want="wine-build smoke test: $debugger attached to the $arch process, $verb the break-in"
    if ! grep -q "$want" "$log"; then
        echo "Error: attach.exe for $debugger on the $arch process ($mode) did not print '$want'"
        cat "$log"
        smoke_stop
        exit 1
    fi
    grep "wine-build smoke test: $debugger attached" "$log" | sed 's/^/    /'
}

# check_terminate_runs <env-command>...: build smoke/terminate.c for each arch
# of SMOKE_PE_ARCHS and run it in the booted throwaway prefix, and exit with
# the log unless every case passed. It terminates threads inside calls on an
# event, in waits, alertable ones and ones on two events included, in
# DuplicateHandle() and CloseHandle(), while they map new msync pages and in
# VirtualQuery(), and runs no case that allocates on ntdll's unix side
# meanwhile, checks that terminated threads leave no memory behind that
# nothing uses, and that other threads go on after one was terminated inside a
# unix call (see the program's header comment); the program prints each
# case's name before it runs it. A hang or a printed failure ends the run; a
# lock left held shows as a hang. On a current Mac that was busy with builds a
# clean run took at most 14 seconds. A hosted runner took 30 seconds for the
# aarch64 program, 5 times as long as a current Mac, and the i686 one takes
# longer. On an idle Mac the aarch64 program can take longer too, as the
# threads of its random case keep a lock of ntdll busy that its main thread
# needs: with all 2000 rounds it took 6 to 60 seconds in 10 runs. The case
# therefore stops after 20 seconds. The other cases take about 4 seconds
# together.
check_terminate_runs() {
    local arch exe log want last
    for arch in $SMOKE_PE_ARCHS; do
        exe="$TMP_DIR/terminate-$arch.exe"
        log="$TMP_DIR/terminate-$arch.log"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/terminate.c"
        time_mark "smoke: terminate.exe $arch"
        echo "  Running terminate.exe for $arch..."
        run_limited 180 "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
        last=$(grep "wine-build smoke test: $arch case " "$log" | tail -n 1 | tr -d '\r' | sed 's/.* case //')
        smoke_check "terminate.exe for $arch, in case '$last'," 180 "$log"
        want="wine-build smoke test: $arch TerminateThread cases passed"
        if ! grep -q "$want" "$log"; then
            echo "Error: terminate.exe for $arch did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "$want" "$log" | sed 's/^/    /'
    done
}

# check_ntdll_runs <env-command>...: build smoke/ntdll.c for each arch of
# SMOKE_PE_ARCHS and run it in the booted throwaway prefix, and exit with the
# log unless every case passed: LDT selector queries, the time a native block
# takes to grow in many steps against few, and on aarch64 and x86_64
# WriteProcessMemory(), through the pseudo handle and a real one, and ReadFile()
# into a page of the process that native code ran on after it was made writable
# and executable, the reads while another thread runs that code, and on aarch64
# NtWriteVirtualMemory() from a source overlapping from above and from below
# into a range that runs from a writable page into such a page, and on aarch64
# and x86_64 ntdll's cross-process work list with a flush requested while it was
# empty, and replies of the wineserver into pages with a write watch, and on
# aarch64 into a page that native code ran on, and on every arch writes of
# another process into a page that code ran on and into pages with a write
# watch, which must then count as written, also while its threads are suspended,
# and of the process itself into the latter, and memory calls with a result
# pointer that is not accessible, which must leave the memory calls of other
# threads working, and on aarch64 code running while its page is made writable
# and back, and on x86_64 new code while writes to executable memory raise
# exceptions, and on both exceptions in and below code without unwind data, and
# on every arch Linux system calls of native code of the program, and its own
# file opened through GLOBALROOT, and the performance counter across threads, with
# bad pointers, and on aarch64 against the one of the other two programs, and on
# x86_64 whether ntdll reads the CPU's counter for it, and on aarch64 and i686 a
# thread that sets its own context from a bad pointer, and on every arch a fault
# on a stack without room for the exception and the recovery from stack overflows,
# and on i686 and x86_64 MXCSR in the context of a fault (smoke/ntdll.c says how).
# The aarch64 program also changes pages of the other two, so all are built
# first. A failed case prints why and ends the program.
# It waits only for its own threads and for the processes it starts. A clean run
# takes 0.4 to 0.8 seconds, for aarch64 2.1 to 2.8, since it starts the other two
# programs again for each case. GitHub's runners take three to four times as long,
# up to about 11. A block that is copied on every step adds half a second, and up
# to 2 on a busy Mac, so the limit of 15 seconds lets such a run print its ratio
# too.
check_ntdll_runs() {
    local arch exe log want last
    for arch in $SMOKE_PE_ARCHS; do
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$TMP_DIR/ntdll-$arch.exe" "$REPO_DIR/smoke/ntdll.c" -ladvapi32
    done
    for arch in $SMOKE_PE_ARCHS; do
        exe="$TMP_DIR/ntdll-$arch.exe"
        log="$TMP_DIR/ntdll-$arch.log"
        time_mark "smoke: ntdll.exe $arch"
        echo "  Running ntdll.exe for $arch..."
        run_limited 15 "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
        last=$(grep "wine-build smoke test: $arch case " "$log" | tail -n 1 | tr -d '\r' | sed 's/.* case //')
        smoke_check "ntdll.exe for $arch, in case '$last'," 15 "$log"
        want="wine-build smoke test: $arch ntdll cases passed"
        if ! grep -q "$want" "$log"; then
            echo "Error: ntdll.exe for $arch did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep -e "$want" -e "grew a native block" -e "reads the clock" "$log" | tr -d '\r' | sed 's/^/    /'
    done
}

# check_overlapped_runs <env-command>...: build smoke/overlapped.c for each
# arch of SMOKE_PE_ARCHS and run it in the booted throwaway prefix, and exit
# with the log unless overlapped reads on a named pipe and a loopback socket
# completed with their OVERLAPPED at each offset 0 to 15 from a 64-byte
# boundary, as on Windows: on ARM64, an atomic store or load of the status
# that spans a 16-byte boundary faults (smoke/overlapped.c says how). A failed
# read prints a line; the fault ends the process. Clean runs took at most
# 0.04 seconds for aarch64, 0.05 for x86_64 and 0.07 for i686 in 60 runs each
# with the wineserver already running, as here. The limit is that of
# check_exceptflags_runs, whose programs take as long, and the program's own
# wait for a read gives up after a second, within it.
OVERLAPPED_SECS=2
check_overlapped_runs() {
    local arch exe log want
    for arch in $SMOKE_PE_ARCHS; do
        exe="$TMP_DIR/overlapped-$arch.exe"
        log="$TMP_DIR/overlapped-$arch.log"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/overlapped.c" -lws2_32
        time_mark "smoke: overlapped.exe $arch"
        echo "  Running overlapped.exe for $arch..."
        run_limited "$OVERLAPPED_SECS" "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
        smoke_check "overlapped.exe for $arch" "$OVERLAPPED_SECS" "$log"
        want="wine-build smoke test: $arch overlapped check ok"
        if ! grep -q "$want" "$log"; then
            echo "Error: overlapped.exe for $arch did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        echo "    $want"
    done
}

# check_tls_runs <env-command>...: build smoke/tls.c for each arch of
# SMOKE_PE_ARCHS and the DLL smoke/tlscount.c beside it, run the program in
# the booted throwaway prefix, and exit with the log unless a thread it starts
# with CreateThread() got its own copy of a thread-local variable with the
# variable's initial value, one DLL_THREAD_ATTACH and one DLL_THREAD_DETACH
# in the DLL and its FLS callback at exit (smoke/tls.c says how). The
# program's own wait of 5 seconds ends a failure, so the limit, that of
# run_attach, only catches a hang of Wine itself.
check_tls_runs() {
    local arch exe log want
    for arch in $SMOKE_PE_ARCHS; do
        exe="$TMP_DIR/tls-$arch.exe"
        log="$TMP_DIR/tls-$arch.log"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/tls.c"
        # Beside the program, which loads it by its name
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -shared -o "$TMP_DIR/tlscount-$arch.dll" \
            "$REPO_DIR/smoke/tlscount.c"
        time_mark "smoke: tls.exe $arch"
        echo "  Running tls.exe for $arch..."
        run_limited 10 "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
        smoke_check "tls.exe for $arch" 10 "$log"
        want="wine-build smoke test: $arch tls check ok"
        if ! grep -q "$want" "$log"; then
            echo "Error: tls.exe for $arch did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "wine-build smoke test: $arch tls" "$log" | sed 's/^/    /'
    done
}

# check_vcruntime_runs <env-command>...: build smoke/vcruntime.c for each arch
# of SMOKE_PE_ARCHS and run it in the booted throwaway prefix, and exit with
# the log unless vcruntime140.dll in that arch's system directory has a
# version resource with the file version of msvcp140.dll there
# (smoke/vcruntime.c says why). Clean runs took 0.2 seconds; it has no
# waits, so the limit is that of check_exceptflags_runs.
check_vcruntime_runs() {
    local arch exe log want
    for arch in $SMOKE_PE_ARCHS; do
        exe="$TMP_DIR/vcruntime-$arch.exe"
        log="$TMP_DIR/vcruntime-$arch.log"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/vcruntime.c" -lversion
        time_mark "smoke: vcruntime.exe $arch"
        echo "  Running vcruntime.exe for $arch..."
        run_limited 2 "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
        smoke_check "vcruntime.exe for $arch" 2 "$log"
        want="wine-build smoke test: $arch vcruntime version ok"
        if ! grep -q "$want" "$log"; then
            echo "Error: vcruntime.exe for $arch did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "wine-build smoke test: $arch vcruntime version:" "$log" | sed 's/^/    /'
    done
}

# check_clrhost_runs <env-command>...: build smoke/clrhost.c for each arch of
# SMOKE_PE_ARCHS and run it in the booted throwaway prefix, and exit with the
# log unless it started the .NET Framework runtime of the bundle's Wine Mono
# through both hosting APIs (smoke/clrhost.c says how and why). Clean runs
# took at most 0.5 seconds, for i686 under FEX; the limit leaves room for a
# slower runner, since the runtime loads its corlib in each Start.
check_clrhost_runs() {
    local arch exe log want
    for arch in $SMOKE_PE_ARCHS; do
        exe="$TMP_DIR/clrhost-$arch.exe"
        log="$TMP_DIR/clrhost-$arch.log"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/clrhost.c"
        time_mark "smoke: clrhost.exe $arch"
        echo "  Running clrhost.exe for $arch..."
        run_limited 5 "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
        smoke_check "clrhost.exe for $arch" 5 "$log"
        want="wine-build smoke test: $arch clr host ok"
        if ! grep -q "$want" "$log"; then
            echo "Error: clrhost.exe for $arch did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "wine-build smoke test: $arch clr host:" "$log" | sed 's/^/    /'
    done
}

# check_native_dotnet_kept <env-command>...: boot a prefix of its own that has
# a clr.dll where Microsoft's .NET Framework 4 has it, and exit if the boot
# installed the support package of Wine Mono beside it, whose mscorlib.dll,
# csc.exe and machine.config would replace Microsoft's. A program without
# Wine's DLL signature stands in for clr.dll, since only that is looked at.
# check_clrhost_runs shows that a prefix without one gets the package.
check_native_dotnet_kept() {
    local prefix="$TMP_DIR/dotnet-prefix" log="$TMP_DIR/dotnet.log" framework
    framework="$prefix/drive_c/windows/Microsoft.NET/Framework64/v4.0.30319"
    time_mark "smoke: prefix with Microsoft's .NET Framework"
    echo "  Booting a prefix that has a clr.dll of Microsoft's .NET Framework..."
    mkdir -p "$framework"
    cp "$TMP_DIR/hello-x86_64.exe" "$framework/clr.dll"
    run_limited 600 "$log" "$@" WINEPREFIX="$prefix" "$WINE_DIR/bin/wine" cmd /c exit
    smoke_check "the boot of a prefix with a clr.dll (cmd /c exit)" 600 "$log"
    WINEPREFIX="$prefix" "$WINE_DIR/bin/wineserver" -k 2>/dev/null || true
    if [ ! -e "$prefix/drive_c/windows/system32/mscoree.dll" ]; then
        echo "Error: the boot of a prefix with a clr.dll did not set it up"
        cat "$log"
        smoke_stop
        exit 1
    fi
    if [ -e "$framework/mscorlib.dll" ]; then
        echo "Error: the boot of a prefix with Microsoft's .NET Framework installed the support"
        echo "package of Wine Mono over it (install_wine_mono in the Wine source's dlls/mscoree)"
        smoke_stop
        exit 1
    fi
}

# check_regdlls_runs <env-command>...: register the DLLs built from
# smoke/regdlls.c with an INF file and rundll32.exe in the booted throwaway
# prefix, the way wineboot runs wine.inf when it creates or updates a prefix,
# and exit with the log unless
# - the DLL that stands in for Microsoft's mscoree.dll gets S_OK from the
#   mscorwks.dll of each runtime of Wine Mono's support package, and the
#   process ends when that DLL passes CorExitProcess on to it; the package
#   has 32-bit ones only, so this part is for i686, and
# - the DLL after one that crashes is registered too, in the 32-bit and in
#   the native rundll32.exe.
# Where either fails, the first start of a new bundle in an old prefix can
# wait for a crash dialog. There are no waits; clean runs took 0.24 to 1.43
# seconds on an M5 Max that ran up to three other test runs and a build
# beside them. The limit of 8 is more than five times the slowest.
check_regdlls_runs() {
    local arch part dir parts sys log want name
    for arch in i686 aarch64; do
        dir="$TMP_DIR/prefix/drive_c/regdlls-$arch"
        log="$TMP_DIR/regdlls-$arch.log"
        parts="CRASH LAST"
        sys=system32
        if [ "$arch" = i686 ]; then
            parts="SHIM $parts"
            sys=syswow64
        fi
        mkdir "$dir"
        # shellcheck disable=SC2016 # $CHICAGO$ is the signature, not a variable
        printf '[Version]\r\nSignature="$CHICAGO$"\r\n[Install]\r\nRegisterDlls=Dlls\r\n[Dlls]\r\n' >"$dir/regdlls.inf"
        for part in $parts; do
            name="$part.dll"
            [ "$part" != SHIM ] || name=mscoree.dll
            "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -shared "-DREGDLLS_$part" -o "$dir/$name" \
                "$REPO_DIR/smoke/regdlls.c" -Wl,--kill-at
            printf '01,,%s,1\r\n' "$name" >>"$dir/regdlls.inf"
        done
        time_mark "smoke: regdlls.inf $arch"
        echo "  Registering the DLLs of regdlls.inf for $arch..."
        run_limited 8 "$log" "$@" "$WINE_DIR/bin/wine" "C:\\windows\\$sys\\rundll32.exe" \
            setupapi,InstallHinfSection Install 128 "C:\\regdlls-$arch\\regdlls.inf"
        smoke_check "the registration of regdlls.inf for $arch" 8 "$log"
        for want in "runtimes ok" "CorExitProcess" "after a crash ok"; do
            [ "$arch" = i686 ] || [ "$want" = "after a crash ok" ] || continue
            if ! grep -q "wine-build smoke test: $arch registration: $want" "$log"; then
                echo "Error: the registration of regdlls.inf for $arch did not print '$want'"
                cat "$log"
                smoke_stop
                exit 1
            fi
        done
        grep "wine-build smoke test: $arch registration:" "$log" | sed 's/^/    /'
    done
}

# check_netshim_runs <env-command>...: build smoke/netshim.c as a program and
# as its stand-in for Microsoft's mscoree.dll, run each of its cases in the
# booted throwaway prefix, and exit with the log unless mscorwks.dll calls no
# function of that DLL that would call it again, gets a program for .NET
# Framework 2.0 to run on version 4 when that is there, and still passes its
# calls on to Wine's mscoree.dll (smoke/netshim.c says how). Only the 32-bit
# part of Wine Mono's support package has a mscorwks.dll. There are no waits;
# clean runs took at most 0.14 seconds.
check_netshim_runs() {
    local dir="$TMP_DIR/netshim" case log want cc="$MINGW_DIR/bin/i686-w64-mingw32-clang"
    mkdir "$dir"
    "$cc" -O2 -o "$dir/netshim.exe" "$REPO_DIR/smoke/netshim.c"
    "$cc" -O2 -shared -DNETSHIM_DLL -o "$dir/mscoree.dll" "$REPO_DIR/smoke/netshim.c" -Wl,--kill-at
    for case in four none wine; do
        # The wine case must not find the stand-in.
        [ "$case" != wine ] || rm "$dir/mscoree.dll"
        log="$TMP_DIR/netshim-$case.log"
        time_mark "smoke: netshim.exe $case"
        echo "  Running netshim.exe $case..."
        run_limited 3 "$log" "$@" "$WINE_DIR/bin/wine" "$dir/netshim.exe" "$case"
        smoke_check "netshim.exe $case" 3 "$log"
        want="wine-build smoke test: i686 net shim $case ok"
        if ! grep -q "$want" "$log"; then
            echo "Error: netshim.exe $case did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        echo "    $want"
    done
}

# check_d3dkmtprio_runs <env-command>...: build smoke/d3dkmtprio.c for each
# arch of SMOKE_PE_ARCHS and run it in the booted throwaway prefix, and exit
# with the log unless gdi32.dll exports D3DKMTSetProcessSchedulingPriorityClass
# and a call of it returns (smoke/d3dkmtprio.c says why). It has no waits, so
# the limit is that of check_vcruntime_runs.
check_d3dkmtprio_runs() {
    local arch exe log want
    for arch in $SMOKE_PE_ARCHS; do
        exe="$TMP_DIR/d3dkmtprio-$arch.exe"
        log="$TMP_DIR/d3dkmtprio-$arch.log"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/d3dkmtprio.c"
        time_mark "smoke: d3dkmtprio.exe $arch"
        echo "  Running d3dkmtprio.exe for $arch..."
        run_limited 2 "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
        smoke_check "d3dkmtprio.exe for $arch" 2 "$log"
        want="wine-build smoke test: $arch d3dkmt priority ok"
        if ! grep -q "$want" "$log"; then
            echo "Error: d3dkmtprio.exe for $arch did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "wine-build smoke test: $arch d3dkmt priority:" "$log" | sed 's/^/    /'
    done
}

# check_d3dversion_runs <env-command>...: build smoke/d3dversion.c for each
# arch of SMOKE_PE_ARCHS and run it in the booted throwaway prefix on
# d3d9.dll, with the mtld3d tree the built-in rules give, and the i686 build
# on d3d8.dll: with no rule, which gets mtld3d's d3d8 tree from the built-in
# rules, and, when D3D8_IMPLS has wined3d, with a WINE_COMPATDB rule that
# sets d3d8=wined3d and with one that sets d3d9=wined3d, which both get
# Wine's. Exit with the log unless each run read the file version and the
# ProductName of the DLL of its tree through the placeholder in its system
# directory (smoke/d3dversion.c says how and why). Clean runs took at most
# 0.05 seconds; it has no waits, so the limit is that of check_vcruntime_runs.
check_d3dversion_runs() {
    local arch exe
    [ "${D3D9_IMPLS%% *}" = mtld3d ] || return 0
    for arch in $SMOKE_PE_ARCHS; do
        exe="$TMP_DIR/d3dversion-$arch.exe"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/d3dversion.c" -lversion
        run_d3dversion "$arch" d3d9 mtld3d "" "$@" "$WINE_DIR/bin/wine" "$exe" d3d9.dll=mtld3d
    done
    exe="$TMP_DIR/d3dversion-i686.exe"
    if in_list mtld3d "$D3D8_IMPLS"; then
        run_d3dversion i686 d3d8 mtld3d "" "$@" "$WINE_DIR/bin/wine" "$exe" d3d8.dll=mtld3d
    fi
    in_list wined3d "$D3D8_IMPLS" || return 0
    run_d3dversion i686 d3d8 wined3d d3d8=wined3d "$@" \
        WINE_COMPATDB="exe=d3dversion-i686.exe;d3d8=wined3d" \
        "$WINE_DIR/bin/wine" "$exe" d3d8.dll=wined3d
    run_d3dversion i686 d3d8 wined3d d3d9=wined3d "$@" \
        WINE_COMPATDB="exe=d3dversion-i686.exe;d3d9=wined3d" \
        "$WINE_DIR/bin/wine" "$exe" d3d8.dll=wined3d
}

# run_d3dversion <arch> <family> <tree> <setting> <command>...: run the
# d3dversion.exe for <arch> that <command> starts on <family>.dll, and exit
# with its log unless compatdb.so gave it the <tree> tree of <family> and the
# program found the version of that tree's DLL. <setting> is what the
# WINE_COMPATDB rule <command> sets, "" for none; it names the run and its
# log.
run_d3dversion() {
    local arch="$1" family="$2" tree="$3" setting="$4" log want label
    shift 4
    label="d3dversion.exe for $arch on $family.dll"
    log="$TMP_DIR/d3dversion-$arch-$family.log"
    if [ -n "$setting" ]; then
        label+=" with $setting"
        log="$TMP_DIR/d3dversion-$arch-$family-${setting//[;=]/-}.log"
    fi
    time_mark "smoke: $label"
    echo "  Running $label..."
    run_limited 2 "$log" "$@"
    smoke_check "$label" 2 "$log"
    check_rules_read "$label" "$log"
    for want in "compatdb: .*$family = $tree (from" "wine-build smoke test: $arch d3d version ok"; do
        if ! grep -q "$want" "$log"; then
            echo "Error: $label did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
    done
    grep "wine-build smoke test: $arch d3d version:" "$log" | sed 's/^/    /'
}

# check_reloc_runs <env-command>...: build smoke/reloc.c for each arch of
# SMOKE_PE_ARCHS, let it write a copy of itself whose base relocation
# directory points into the zero fill of .data, as in an NSIS installer with
# a mingw stub, and run both in the booted throwaway prefix. Exit with the log
# unless the program is consistent where the loader put it and the copy runs
# at its preferred base, as Windows runs such an exe; moved, the copy gets no
# fixups (smoke/reloc.c says how). Neither waits; a copy moved without
# fixups crashes, and winedbg writes its backtrace within the limit, that of
# check_tls_runs.
check_reloc_runs() {
    local arch exe stale log want
    for arch in $SMOKE_PE_ARCHS; do
        exe="$TMP_DIR/reloc-$arch.exe"
        stale="$TMP_DIR/reloc-stale-$arch.exe"
        log="$TMP_DIR/reloc-$arch.log"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -Wl,--dynamicbase -o "$exe" "$REPO_DIR/smoke/reloc.c"
        time_mark "smoke: reloc.exe $arch"
        echo "  Running reloc.exe for $arch and its copy with a stale relocation directory..."
        run_limited 10 "$log" "$@" "$WINE_DIR/bin/wine" "$exe" stale "$stale"
        smoke_check "reloc.exe for $arch writing its copy" 10 "$log"
        if ! grep -q "wine-build smoke test: $arch reloc: wrote " "$log"; then
            echo "Error: reloc.exe for $arch did not write its copy"
            cat "$log"
            smoke_stop
            exit 1
        fi
        log="$TMP_DIR/reloc-$arch-good.log"
        run_limited 10 "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
        smoke_check "reloc.exe for $arch" 10 "$log"
        want="wine-build smoke test: $arch reloc: pointers consistent ("
        if ! grep -qF "$want" "$log"; then
            echo "Error: reloc.exe for $arch did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        log="$TMP_DIR/reloc-stale-$arch.log"
        run_limited 10 "$log" "$@" "$WINE_DIR/bin/wine" "$stale"
        smoke_check "reloc.exe for $arch with a stale relocation directory" 10 "$log"
        want="wine-build smoke test: $arch reloc: pointers consistent (at preferred base)"
        if ! grep -qF "$want" "$log"; then
            echo "Error: reloc.exe for $arch with a stale relocation directory did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "wine-build smoke test: $arch reloc: " "$log" | sed 's/^/    /'
    done
}

# check_menurect_runs <env-command>...: build smoke/menurect.c for each arch of
# SMOKE_PE_ARCHS and run it in the booted throwaway prefix, and exit with the
# log unless GetMenuItemRect() and MenuItemFromPoint() recomputed an
# invalidated menu bar with an owner-drawn item, which sends WM_MEASUREITEM,
# without the process aborting in user_check_not_lock() (smoke/menurect.c
# says how). Its window makes win32u start explorer.exe /desktop and wait up
# to 10 seconds for it: the wineserver closes a desktop a second after its
# last user left, and the checks before this one open no window. Clean runs
# took 0.3 to 0.6 seconds on a current Mac and up to 2.8 on the hosted CI
# runner. The limit of 9 seconds is the shortest whole one past three times
# that, and below Wine's wait, so a hung explorer.exe is still listed and
# sampled.
check_menurect_runs() {
    local arch exe log want
    for arch in $SMOKE_PE_ARCHS; do
        exe="$TMP_DIR/menurect-$arch.exe"
        log="$TMP_DIR/menurect-$arch.log"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/menurect.c"
        time_mark "smoke: menurect.exe $arch"
        echo "  Running menurect.exe for $arch..."
        run_limited 9 "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
        smoke_check "menurect.exe for $arch" 9 "$log"
        want="wine-build smoke test: $arch menu rect ok"
        if ! grep -q "$want" "$log"; then
            echo "Error: menurect.exe for $arch did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "wine-build smoke test: $arch menu rect:" "$log" | sed 's/^/    /'
    done
}

# check_imeopen_runs <env-command>...: build smoke/imeopen.c for each arch of
# SMOKE_PE_ARCHS and run it in the booted throwaway prefix, and exit with the
# log unless an input context that becomes active after the driver sent the open
# status of the macOS input method gets it, and one that the program opens or
# closes itself after that stays as it is when the same status comes again
# (mach9 #711). It needs no input method and shows no window. Clean runs took
# 0.3 to 1.6 seconds, and the limit is that of check_menurect_runs.
check_imeopen_runs() {
    local arch exe log want
    for arch in $SMOKE_PE_ARCHS; do
        exe="$TMP_DIR/imeopen-$arch.exe"
        log="$TMP_DIR/imeopen-$arch.log"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/imeopen.c" -limm32
        time_mark "smoke: imeopen.exe $arch"
        echo "  Running imeopen.exe for $arch..."
        run_limited 9 "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
        smoke_check "imeopen.exe for $arch" 9 "$log"
        want="wine-build smoke test: $arch ime open ok"
        if ! grep -q "$want" "$log"; then
            echo "Error: imeopen.exe for $arch did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        echo "    $(grep -c "wine-build smoke test: $arch ime open: " "$log") checks passed"
    done
}

# check_unixcall_runs <env-command>...: build smoke/unixcall.c for aarch64 and
# its unix library smoke/unixhold.c for the host beside it, run each case in
# the booted throwaway prefix as a process of its own, and exit with the log
# unless every case ended with its status and printed its line. A thread
# killed while it runs the code of a unix call, which holds a lock that the
# thread's thread-local destructor takes too, has to end only when the call
# returns: through the end of the process (exit, suspended-exit) and through
# TerminateThread() (terminate, suspended-terminate), each also while the
# thread is suspended; a call that does not return must not keep the process
# (exit-held, terminate-held); the wineserver signals the thread only once
# the call returned, or after its limit of a second (terminate-timeout); and
# a request the thread makes from the call after the kill, which ends the
# process's other thread, leaves the wineserver running (terminate-exit).
# At the end of the process the main thread, which runs the Cocoa run loop
# without a TEB, runs on with its server requests failing: the main queue and
# the main run loop stay on it, and waits for blocks on them end
# (main-queue); a SIGQUIT to it neither ends the unix process nor moves the
# main queue (main-quit); a process whose exit handler sleeps for 0.6 seconds
# after it closed its server socket ends with its own status, not by the
# wineserver's SIGKILL (exit-slow); and a process that lingers for its child
# stays until the child exits (linger, as the process WINE_COMPATDB_APP_PID
# names, like check_linger_runs). The exit, held, main-thread and exit-slow
# cases end with 42 (smoke/unixcall.c says how). The program is aarch64 only:
# an x86 program has no unix call of its own. A clean case other than the
# main-thread ones and exit-slow took at most 0.16 seconds in 100 runs, and
# the program's own waits give up after a second. The limit of 2 seconds is
# the shortest whole one past three times that and past those waits, and far
# below the 30 seconds the held cases' call keeps its lock, so it fails a
# process that waits for the call. main-quit took at most 0.63 seconds in 50
# runs on the bundle and fits it too: its three waits give up after 0.4
# seconds each, so with the 0.3 seconds it waits after its SIGQUIT a failing
# run prints its line within the limit. terminate-timeout waits out the
# wineserver's second first, and main-queue waits up to 2 seconds for the
# main thread, so each gets one more. exit-slow adds its handler's 0.6
# seconds to the clean 0.16, and 3 is the shortest whole limit past three
# times that. linger took at most 3.9 seconds in 50 runs on the bundle, as
# its child exits 2 seconds after the parent; 12 is the shortest whole limit
# past three times that.
check_unixcall_runs() {
    local exe="$TMP_DIR/unixcall-aarch64.exe" log name want secs
    "$MINGW_DIR/bin/aarch64-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/unixcall.c"
    # Beside the program, which loads it by its path
    xcrun clang -O2 -shared -o "$TMP_DIR/unixhold.so" "$REPO_DIR/smoke/unixhold.c" -framework CoreFoundation
    for name in exit suspended-exit exit-held terminate suspended-terminate terminate-held terminate-timeout \
        terminate-exit main-queue main-quit exit-slow; do
        log="$TMP_DIR/unixcall-$name.log"
        want=0
        case "$name" in exit | suspended-exit | exit-held | terminate-held | main-queue | main-quit | exit-slow) want=42 ;; esac
        secs=2
        case "$name" in terminate-timeout | main-queue | exit-slow) secs=3 ;; esac
        time_mark "smoke: unixcall.exe $name"
        echo "  Running unixcall.exe $name..."
        run_limited "$secs" "$log" "$@" "$WINE_DIR/bin/wine" "$exe" "$name"
        if [ "$RUN_STATUS" -eq 142 ]; then
            echo "Error: unixcall.exe $name did not exit within $secs seconds"
        elif [ "$RUN_STATUS" -ne "$want" ]; then
            echo "Error: unixcall.exe $name ended with status $RUN_STATUS, not $want"
        elif ! grep -q "wine-build smoke test: aarch64 $name check ok" "$log"; then
            echo "Error: unixcall.exe $name did not print 'wine-build smoke test: aarch64 $name check ok'"
        else
            check_freetype "unixcall.exe $name" "$log"
            grep "wine-build smoke test: aarch64 $name" "$log" | sed 's/^/    /'
            continue
        fi
        cat "$log"
        smoke_stop
        exit 1
    done

    time_mark "smoke: unixcall.exe linger"
    echo "  Running unixcall.exe linger as the process WINE_COMPATDB_APP_PID names..."
    log="$TMP_DIR/unixcall-linger.log"
    # shellcheck disable=SC2016 # expanded by the shell the command starts
    run_limited 12 "$log" "$@" sh -c 'export WINE_COMPATDB_APP_PID=$$; exec "$0" "$@"' \
        "$WINE_DIR/bin/wine" "$exe" linger
    linger_status "unixcall.exe linger" "$log"
    for want in "compatdb:   linger_at_exit = on, WINE_COMPATDB_APP_PID=" \
        "wine-build smoke test: aarch64 linger child: parent exited with 42" \
        "wine-build smoke test: aarch64 linger child exits"; do
        if ! grep -qF "$want" "$log"; then
            echo "Error: unixcall.exe linger did not print '$want' before wine returned"
            cat "$log"
            smoke_stop
            exit 1
        fi
    done
    grep "wine-build smoke test: aarch64 linger child" "$log" | sed 's/^/    /'
}

# check_unixfault_runs <env-command>...: build smoke/unixfault.c for each arch
# of SMOKE_PE_ARCHS, for x86_64 also as the ARM64EC DLL unixfaultec.dll, and
# its unix library smoke/unixfaultlib.c for the host beside it, run each case
# in the booted throwaway prefix as a process of its own, and exit with the
# log unless an abort() in a unix call ended the process with
# EXCEPTION_WINE_ASSERTION, whose low 8 bits are 1, without the call
# returning, and a read of address 0 in one returned STATUS_ACCESS_VIOLATION
# from the call (smoke/unixfault.c says why). A clean case took at most 0.2
# seconds; the limit of 2 seconds, as check_unixcall_runs has, catches an
# abort whose exception dispatch hangs.
UNIXFAULT_SECS=2
check_unixfault_runs() {
    local arch exe log case want
    xcrun clang -O2 -shared -o "$TMP_DIR/unixfaultlib.so" "$REPO_DIR/smoke/unixfaultlib.c"
    "$MINGW_DIR/bin/arm64ec-w64-mingw32-clang" -O2 -shared -DUNIXFAULT_DLL \
        -o "$TMP_DIR/unixfaultec.dll" "$REPO_DIR/smoke/unixfault.c"
    for arch in $SMOKE_PE_ARCHS; do
        exe="$TMP_DIR/unixfault-$arch.exe"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/unixfault.c"
        for case in abort null; do
            log="$TMP_DIR/unixfault-$arch-$case.log"
            time_mark "smoke: unixfault.exe $arch $case"
            echo "  Running unixfault.exe $case for $arch..."
            run_limited "$UNIXFAULT_SECS" "$log" "$@" "$WINE_DIR/bin/wine" "$exe" "$case"
            want=0
            [ "$case" = abort ] && want=1
            if [ "$RUN_STATUS" -eq 142 ]; then
                echo "Error: unixfault.exe $case for $arch did not exit within $UNIXFAULT_SECS seconds"
            elif ! grep -q "wine-build smoke test: $arch $case calling" "$log"; then
                echo "Error: unixfault.exe $case for $arch did not reach the unix call"
            elif [ "$RUN_STATUS" -ne "$want" ]; then
                echo "Error: unixfault.exe $case for $arch ended with status $RUN_STATUS, not $want"
            elif [ "$case" = abort ] && grep -q "wine-build smoke test: $arch abort failed" "$log"; then
                echo "Error: the unix call that called abort() returned to unixfault.exe for $arch"
            elif [ "$case" = null ] && ! grep -q "wine-build smoke test: $arch null check ok" "$log"; then
                echo "Error: unixfault.exe null for $arch did not print 'wine-build smoke test: $arch null check ok'"
            else
                echo "    $arch $case: status $RUN_STATUS"
                continue
            fi
            cat "$log"
            smoke_stop
            exit 1
        done
    done
}

# check_unixload_runs <env-command>...: build smoke/unixload.c for each arch of
# SMOKE_PE_ARCHS and its unix library smoke/unixloadlib.c for the host beside
# it, run each case in the booted throwaway prefix as a process of its own,
# and exit with the log unless it printed its check line: while a thread is
# suspended inside dlopen() and another has ntdll load a builtin's unix
# library (load) or unload a builtin whose unix library is loaded (unload),
# VirtualQuery() has to return (smoke/unixload.c says how). A failure prints
# a line; a deadlock leaves the program in VirtualQuery() until the limit.
# The library's constructor runs for a second and the program waits 0.6
# seconds of its own before it resumes the thread; a clean run took at most
# 1.11 seconds in 60 runs, and the limit of 4 is the shortest whole one past
# three times that.
UNIXLOAD_SECS=4
check_unixload_runs() {
    local arch exe log want case
    xcrun clang -O2 -shared -o "$TMP_DIR/unixloadlib.so" "$REPO_DIR/smoke/unixloadlib.c"
    for arch in $SMOKE_PE_ARCHS; do
        exe="$TMP_DIR/unixload-$arch.exe"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/unixload.c"
        for case in load unload; do
            log="$TMP_DIR/unixload-$arch-$case.log"
            time_mark "smoke: unixload.exe $arch $case"
            echo "  Running unixload.exe $case for $arch..."
            run_limited "$UNIXLOAD_SECS" "$log" "$@" "$WINE_DIR/bin/wine" "$exe" "$case"
            smoke_check "unixload.exe $case for $arch" "$UNIXLOAD_SECS" "$log"
            want="wine-build smoke test: $arch unixload $case check ok"
            if ! grep -q "$want" "$log"; then
                echo "Error: unixload.exe $case for $arch did not print '$want'"
                cat "$log"
                smoke_stop
                exit 1
            fi
            echo "    $want"
        done
    done
}

# check_steamclient_runs <env-command>...: build smoke/steamclient.c for i686,
# x86_64 and aarch64 as a program, as the fake Valve DLL steamclient.dll or
# steamclient64.dll, as a stub lsteamclient.dll and, for x86_64, as the
# tier0_s64.dll the fake imports from, run the program in the booted
# throwaway prefix from a directory of its own per case, and exit with the
# log unless it printed its check line: with no lsteamclient.dll beside it
# the fake loads as it is (inert), and with one ntdll redirects the fake's
# exports to it (redirect), for x86_64 once with an x64 and once with an
# ARM64EC lsteamclient.dll (smoke/steamclient.c says what each case checks).
# Valve ships no ARM DLLs; the native case checks that a fake of ARM code,
# ARM64 for aarch64 and ARM64EC for x86_64, with an lsteamclient.dll beside
# it is left as it is, and that ntdll says so in an err line of the module
# channel (STEAMCLIENT_ARM_ERR), which that case's run turns on. The program
# has no waits; with the wineserver running, a clean run took at most 0.35
# seconds in 350 runs, 50 of each case, and at most 1.1 seconds inside the
# bundle step. The limit of 4 is the shortest whole one past three times
# the latter.
STEAMCLIENT_SECS=4
STEAMCLIENT_ARM_ERR="which the redirect to lsteamclient does not support"
check_steamclient_runs() {
    local arch cc src="$REPO_DIR/smoke/steamclient.c" dir exe dll legs leg stub case_dir case debug log want
    for arch in i686 x86_64 aarch64; do
        cc="$MINGW_DIR/bin/$arch-w64-mingw32-clang"
        dir="$TMP_DIR/steamclient-$arch"
        exe="steamclient-$arch.exe"
        mkdir "$dir"
        "$cc" -O2 -o "$dir/$exe" "$src"
        "$cc" -O2 -shared -DSTEAMCLIENT_LSTEAMCLIENT -o "$dir/lsteamclient-$arch.dll" "$src"
        if [ "$arch" = i686 ]; then
            dll=steamclient.dll
            legs="none i686"
            # A known link-time base for the program to compare with. lld sets
            # dynamic base, so the wineserver maps the fake elsewhere.
            "$cc" -O2 -shared -DSTEAMCLIENT_FAKE -Wl,--image-base,0x30000000 -o "$dir/$dll" "$src"
        elif [ "$arch" = aarch64 ]; then
            dll=steamclient64.dll
            legs=native
            "$cc" -O2 -shared -DSTEAMCLIENT_FAKE -o "$dir/native-$dll" "$src"
        else
            dll=steamclient64.dll
            legs="none x86_64 arm64ec native"
            "$cc" -O2 -shared -DSTEAMCLIENT_TIER0 -o "$dir/tier0_s64.dll" \
                -Wl,--out-implib,"$dir/libtier0_s64.a" "$src"
            "$cc" -O2 -shared -DSTEAMCLIENT_FAKE -o "$dir/$dll" "$src" -L"$dir" -ltier0_s64
            "$MINGW_DIR/bin/arm64ec-w64-mingw32-clang" -O2 -shared -DSTEAMCLIENT_LSTEAMCLIENT \
                -o "$dir/lsteamclient-arm64ec.dll" "$src"
            "$MINGW_DIR/bin/arm64ec-w64-mingw32-clang" -O2 -shared -DSTEAMCLIENT_FAKE \
                -o "$dir/native-$dll" "$src"
        fi
        for leg in $legs; do
            case_dir="$dir/$leg"
            mkdir "$case_dir"
            cp "$dir/$exe" "$case_dir/"
            stub=$leg
            debug=-all
            if [ "$leg" = none ]; then
                case=inert
                cp "$dir/$dll" "$case_dir/"
                [ "$arch" = x86_64 ] && cp "$dir/tier0_s64.dll" "$case_dir/"
            elif [ "$leg" = native ]; then
                case=native
                stub=$arch
                debug=-all,err+module
                cp "$dir/native-$dll" "$case_dir/$dll"
                cp "$dir/lsteamclient-$stub.dll" "$case_dir/lsteamclient.dll"
            else
                case=redirect
                cp "$dir/$dll" "$case_dir/"
                cp "$dir/lsteamclient-$stub.dll" "$case_dir/lsteamclient.dll"
            fi
            log="$dir/$leg.log"
            time_mark "smoke: steamclient.exe $arch $case $stub"
            echo "  Running steamclient.exe $case for $arch, lsteamclient.dll: $stub..."
            run_limited "$STEAMCLIENT_SECS" "$log" "$@" WINEDEBUG="$debug" "$WINE_DIR/bin/wine" "$case_dir/$exe" "$case"
            smoke_check "steamclient.exe $case for $arch (lsteamclient.dll: $stub)" "$STEAMCLIENT_SECS" "$log"
            want="wine-build smoke test: $arch steamclient $case check ok"
            if ! grep -q "$want" "$log"; then
                echo "Error: steamclient.exe $case for $arch (lsteamclient.dll: $stub) did not print '$want'"
                cat "$log"
                smoke_stop
                exit 1
            fi
            if [ "$case" = native ] && ! grep -qF "$STEAMCLIENT_ARM_ERR" "$log"; then
                echo "Error: steamclient.exe native for $arch: ntdll did not print '$STEAMCLIENT_ARM_ERR'"
                cat "$log"
                smoke_stop
                exit 1
            fi
            echo "    $want (lsteamclient.dll: $stub)"
        done
    done
}

# check_ecimport_runs <env-command>...: build smoke/ecimport.c as an ARM64EC
# program and as the x64 DLL ecimportx64.dll beside it, link the program
# against an ARM64EC import library of the DLL, run it in the booted throwaway
# prefix, and exit with the log unless its fill, copy and move through the
# DLL's x64 memset, memcpy and memmove gave the right bytes, the imports of
# memmove or memset, calls of the compiler's own, having no exit thunk
# (smoke/ecimport.c says how).
# The program makes three calls and has no waits; the limit is that of
# check_exceptflags_runs.
check_ecimport_runs() {
    local exe="$TMP_DIR/ecimport-x86_64.exe" log="$TMP_DIR/ecimport-x86_64.log"
    local want="wine-build smoke test: x86_64 ecimport check ok"
    "$MINGW_DIR/bin/x86_64-w64-mingw32-clang" -O2 -shared -ffreestanding -fno-builtin -DECIMPORT_DLL \
        -o "$TMP_DIR/ecimportx64.dll" "$REPO_DIR/smoke/ecimport.c"
    printf 'LIBRARY ecimportx64.dll\nEXPORTS\nmemcpy\nmemmove\nmemset\necimport_calls DATA\n' \
        >"$TMP_DIR/ecimportx64.def"
    "$MINGW_DIR/bin/llvm-dlltool" -m arm64ec -d "$TMP_DIR/ecimportx64.def" -l "$TMP_DIR/libecimportx64.a"
    "$MINGW_DIR/bin/arm64ec-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/ecimport.c" \
        -L"$TMP_DIR" -lecimportx64
    time_mark "smoke: ecimport.exe x86_64"
    echo "  Running ecimport.exe for x86_64..."
    run_limited 2 "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
    smoke_check "ecimport.exe for x86_64" 2 "$log"
    if ! grep -q "$want" "$log"; then
        echo "Error: ecimport.exe for x86_64 did not print '$want'"
        cat "$log"
        smoke_stop
        exit 1
    fi
    grep "wine-build smoke test: x86_64 ecimport" "$log" | sed 's/^/    /'
}

# check_linger_runs <env-command>...: build smoke/linger.c for x86_64 and run
# it in the booted throwaway prefix twice. The program starts a child and
# exits with 42, and the child exits 2 seconds after it saw the parent end
# (smoke/linger.c says how).
# - As the process WINE_COMPATDB_APP_PID names, the way a launch from Finder
#   or the Dock sets it: a shell that exports its own pid and execs wine,
#   whose process the program then runs in. compatdb.so has to log
#   linger_at_exit = on, the child has to see the parent end with 42 in under
#   1000 ms, and wine has to return with 42 only after the child's last line.
#   The parent exits right after it starts the child, so its end comes while
#   the child starts up or soon after; 1000 ms leaves room for a slow runner
#   and stays far below the child's own limit of 5000 ms, which a Windows
#   exit held back by the linger would reach.
# - Without the variable: wine has to return with 42 before that line.
# The run that waits for the child takes about 3 seconds, the other about 1;
# the limit is 15 for each. The child of the second run is still there when
# it returns, and smoke_stop ends it.
check_linger_runs() {
    local exe="$TMP_DIR/linger-x86_64.exe" log want waited
    local parent="wine-build smoke test: x86_64 linger child: parent exited with 42"
    local last="wine-build smoke test: x86_64 linger child exits"
    "$MINGW_DIR/bin/x86_64-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/linger.c"

    time_mark "smoke: linger.exe as the app"
    echo "  Running linger.exe as the process WINE_COMPATDB_APP_PID names..."
    log="$TMP_DIR/linger-app.log"
    # shellcheck disable=SC2016 # expanded by the shell the command starts
    run_limited 15 "$log" "$@" sh -c 'export WINE_COMPATDB_APP_PID=$$; exec "$0" "$@"' \
        "$WINE_DIR/bin/wine" "$exe"
    linger_status "linger.exe as the app" "$log"
    for want in "compatdb:   linger_at_exit = on, WINE_COMPATDB_APP_PID=" "$parent" "$last"; do
        if ! grep -qF "$want" "$log"; then
            echo "Error: linger.exe as the app did not print '$want' before wine returned"
            cat "$log"
            smoke_stop
            exit 1
        fi
    done
    waited=$(grep -F "$parent" "$log" | tr -d '\r' | sed -n 's/.*, waited \([0-9][0-9]*\) ms$/\1/p')
    if [ -z "$waited" ] || [ "$waited" -ge 1000 ]; then
        echo "Error: the child of linger.exe as the app waited ${waited:-an unknown number of} ms"
        echo "for its parent's end, not under 1000"
        cat "$log"
        smoke_stop
        exit 1
    fi
    grep -F "$parent" "$log" | sed 's/^/    /'

    time_mark "smoke: linger.exe without WINE_COMPATDB_APP_PID"
    echo "  Running linger.exe without WINE_COMPATDB_APP_PID..."
    log="$TMP_DIR/linger-plain.log"
    run_limited 15 "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
    linger_status "linger.exe without WINE_COMPATDB_APP_PID" "$log"
    want="compatdb:   linger_at_exit = off, WINE_COMPATDB_APP_PID unset"
    if ! grep -qF "$want" "$log" || grep -qF "$last" "$log"; then
        echo "Error: wine did not return before the child of linger.exe exited, or compatdb.so"
        echo "did not print '$want'"
        cat "$log"
        smoke_stop
        exit 1
    fi
    echo "    wine returned with 42 while the child ran."
}

# check_desktopmode_runs <env-command>...: in a persistent wineserver
# (wineserver -p30) of the booted throwaway prefix, run smoke/desktopmode.c
# for aarch64 before, while and after the host program smoke/hostmode.c
# switches the Mac's main display to a mode of another size, each run and each
# switch after the explorer.exe of the run before has exited, and exit with
# the logs unless each run gets a new explorer.exe and reads the display's
# size at that time, in points (RetinaMode is off), as its mode and its
# primary monitor. Only the process that owns the desktop gets the Mac's
# display change events, and explorer.exe exits a second after its last
# client, so no Wine process sees either switch; a new desktop has to read the
# display again rather than the layout the wineserver's registry still holds.
# hostmode keeps its mode until its standard input ends; the runs do not
# inherit the descriptor, so closing it, or the end of this script, sets the
# original mode back. Without another mode on the display, or when the display
# does not take the mode, as a virtual one may not, hostmode says so and the
# check is skipped. A run took 0.6 to 0.9 seconds, and up to 3.7 as the first
# process of a new wineserver right after the bundle changed; small programs
# take up to 4 times as long on a hosted runner, so the limit of a run is 15
# seconds.
check_desktopmode_runs() {
    local exe="$TMP_DIR/desktopmode-aarch64.exe" before changed
    "$MINGW_DIR/bin/aarch64-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/desktopmode.c"
    xcrun clang -O2 -framework ApplicationServices -o "$TMP_DIR/hostmode" "$REPO_DIR/smoke/hostmode.c"
    echo "  Reading the display mode in a persistent wineserver across a change of the Mac's mode..."
    smoke_stop
    # The server must not hold this script's output, which a caller may read
    # through a pipe, and it ends 30 seconds after its last process even when
    # this script exits without smoke_stop.
    "$@" "$WINE_DIR/bin/wineserver" -p30 >"$TMP_DIR/desktopmode-server.log" 2>&1 </dev/null
    HOSTMODE_PID=""
    DESKTOPMODE_EXPLORER=""
    desktopmode_run before "before the change" "" "$@"
    before=$DESKTOPMODE_SIZE
    sleep 2

    if ! hostmode_start desktopmode; then
        smoke_stop
        return 0
    fi
    changed=${HOSTMODE_SET%% points, *}
    if [ "${HOSTMODE_ORIGINAL%% points, *}" != "$before" ]; then
        hostmode_end
        echo "Error: smoke/hostmode.c did not switch the Mac's main display from the $before"
        echo "desktopmode.exe read to another mode:"
        cat "$HOSTMODE_LOG"
        smoke_stop
        exit 1
    fi
    desktopmode_run during "while the Mac's display is at $changed" "$changed" "$@"
    sleep 2
    hostmode_restore
    desktopmode_run after "after the change back" "$before" "$@"
    smoke_stop
}

# hostmode_start <name> [<argument>]: start the smoke/hostmode.c that
# check_desktopmode_runs built, with the argument, its output in
# $TMP_DIR/hostmode-<name>.log (HOSTMODE_LOG) and its standard input on a FIFO
# this shell holds open at descriptor 7, and wait for it to set a mode. Sets
# HOSTMODE_ORIGINAL and HOSTMODE_SET to the modes it printed. Returns 1, saying
# the check is skipped, when the display lists no such mode or does not take it
# (hostmode exits with 3, as a virtual display may), and exits with the log
# when hostmode fails otherwise.
hostmode_start() {
    local fifo="$TMP_DIR/hostmode.in"
    HOSTMODE_LOG="$TMP_DIR/hostmode-$1.log"
    shift
    rm -f "$fifo"
    mkfifo "$fifo"
    "$TMP_DIR/hostmode" "$@" <"$fifo" >"$HOSTMODE_LOG" 2>&1 &
    HOSTMODE_PID=$!
    exec 7>"$fifo"
    for _ in $(seq 150); do
        complete_lines "$HOSTMODE_LOG" 2>/dev/null \
            | grep -qE '^hostmode: (set |not set: |no other mode)' && break
        kill -0 "$HOSTMODE_PID" 2>/dev/null || break
        sleep 0.1
    done
    if grep -qx "hostmode: no other mode" "$HOSTMODE_LOG"; then
        hostmode_end
        echo "    The Mac's main display lists no other mode${1:+ for hostmode $1}: skipped."
        return 1
    fi
    if grep -q "^hostmode: not set: " "$HOSTMODE_LOG"; then
        hostmode_end
        if [ "$HOSTMODE_STATUS" -eq 3 ]; then
            sed 's/^hostmode: /    /' "$HOSTMODE_LOG"
            echo "    The Mac's main display did not take another mode: skipped."
            return 1
        fi
    fi
    HOSTMODE_ORIGINAL=$(sed -n 's/^hostmode: original //p' "$HOSTMODE_LOG")
    HOSTMODE_SET=$(sed -n 's/^hostmode: set //p' "$HOSTMODE_LOG")
    if [ -z "$HOSTMODE_ORIGINAL" ] || [ -z "$HOSTMODE_SET" ]; then
        hostmode_end
        echo "Error: smoke/hostmode.c did not switch the Mac's main display to another mode:"
        cat "$HOSTMODE_LOG"
        smoke_stop
        exit 1
    fi
}

# hostmode_restore: end the smoke/hostmode.c hostmode_start started, print its
# log, and exit with the log unless it set HOSTMODE_ORIGINAL back.
hostmode_restore() {
    hostmode_end
    if [ "$HOSTMODE_STATUS" -ne 0 ] || ! grep -qxF "hostmode: restored $HOSTMODE_ORIGINAL" "$HOSTMODE_LOG"; then
        echo "Error: smoke/hostmode.c did not set the Mac's main display back to $HOSTMODE_ORIGINAL:"
        cat "$HOSTMODE_LOG"
        smoke_stop
        exit 1
    fi
    sed 's/^hostmode: /    /' "$HOSTMODE_LOG"
}

# hostmode_wine_mode <mode>: print a mode as smoke/hostmode.c prints it, "<w>x<h>
# points, <pw>x<ph> pixels, <hz> Hz", as winemac.drv lists it with RetinaMode
# off: "<w>x<h>@<hz>", the rate truncated to whole hertz, and 60 for a rate of 0.
hostmode_wine_mode() {
    local hz=${1##*pixels, }
    hz=${hz% Hz}
    hz=${hz%%.*}
    [ "$hz" != 0 ] || hz=60
    echo "${1%% points, *}@$hz"
}

# hostmode_end: close the standard input of the smoke/hostmode.c
# hostmode_start started, if it runs, wait for it to set the original mode
# back and set HOSTMODE_STATUS to its exit status. Closing, unlike a write,
# cannot raise SIGPIPE here when hostmode has already exited. Past 10 seconds
# hostmode gets SIGTERM, then SIGKILL, whose exit CoreGraphics also reverts
# the mode on, and the check fails with its log.
hostmode_end() {
    local pid="$HOSTMODE_PID" sig="" next
    [ -n "$pid" ] || return 0
    HOSTMODE_PID=""
    exec 7>&-
    for next in TERM KILL ""; do
        for _ in $(seq 100); do
            kill -0 "$pid" 2>/dev/null || break 2
            sleep 0.1
        done
        [ -n "$next" ] || break
        echo "Error: smoke/hostmode.c did not exit after its input ended; sending SIG$next"
        kill -"$next" "$pid" 2>/dev/null || true
        sig=$next
    done
    HOSTMODE_STATUS=0
    wait "$pid" || HOSTMODE_STATUS=$?
    [ -n "$sig" ] || return 0
    cat "$HOSTMODE_LOG"
    smoke_stop
    exit 1
}

# desktopmode_run <name> <what> <size> <env-command>...: run desktopmode.exe
# for check_desktopmode_runs and exit with its log unless it ran under another
# explorer.exe than the run before (DESKTOPMODE_EXPLORER) and read <size>
# (any when empty) as the primary display's mode and the primary monitor's
# size. Sets DESKTOPMODE_SIZE and DESKTOPMODE_EXPLORER.
desktopmode_run() {
    local what="$2" want="$3" log="$TMP_DIR/desktopmode-$1.log" line explorer
    shift 3
    time_mark "smoke: desktopmode.exe $what"
    echo "  Running desktopmode.exe $what..."
    # For a redirection on a function call, bash keeps a copy of the
    # descriptor it closes, at 10 or above, that the programs the function
    # starts inherit; services.exe and the other processes the wineserver
    # keeps would hold hostmode's input open. A subshell closes it for good.
    RUN_STATUS=0
    (
        exec 7>&-
        run_limited 15 "$log" "$@" "$WINE_DIR/bin/wine" "$TMP_DIR/desktopmode-aarch64.exe"
        exit "$RUN_STATUS"
    ) || RUN_STATUS=$?
    [ "$RUN_STATUS" -eq 0 ] || hostmode_end
    smoke_check "desktopmode.exe $what" 15 "$log"
    line=$(grep "^wine-build smoke test: aarch64 desktop mode " "$log" | tr -d '\r') || true
    DESKTOPMODE_SIZE=$(echo "$line" | sed -n 's/.* desktop mode \([0-9]*x[0-9]*\), .*/\1/p')
    explorer=$(echo "$line" | sed -n 's/.*, explorer \([0-9]*\)$/\1/p')
    if [ -z "$DESKTOPMODE_SIZE" ] || [ -z "$explorer" ] ||
        ! echo "$line" | grep -qF ", primary monitor (0,0)-(${DESKTOPMODE_SIZE/x/,}), " ||
        { [ -n "$want" ] && [ "$DESKTOPMODE_SIZE" != "$want" ]; }; then
        hostmode_end
        echo "Error: desktopmode.exe $what did not read ${want:-one size} as the display's"
        echo "mode and primary monitor; a desktop that starts in a running wineserver has to"
        echo "read the display again"
        cat "$log"
        smoke_stop
        exit 1
    fi
    if [ "$explorer" = "$DESKTOPMODE_EXPLORER" ]; then
        hostmode_end
        echo "Error: desktopmode.exe $what ran under the explorer.exe of the run before"
        echo "($explorer), which had to exit within 2 seconds after its last client"
        cat "$log"
        smoke_stop
        exit 1
    fi
    DESKTOPMODE_EXPLORER=$explorer
    echo "    ${line#wine-build smoke test: aarch64 }"
}

# check_modeset_runs <env-command>...: build smoke/modeset.c for aarch64 and
# run it in a new session of the booted throwaway prefix with a WINE_COMPATDB
# rule that turns emulate_modeset off for every process, the desktop's
# included, so the program lists and sets the display's own modes. Exit with
# the log unless compatdb.so handed the value to ntdll and the program prints
# "mode set done": on a display that lists two
# rates 1 Hz apart at the desktop's size, such as 59 and 60 Hz for the 59.94
# and 60 Hz modes of a MacBook Pro's panel, each listed rate set at that size,
# and each rate of a pair set while the other one is current, has to read back
# through ENUM_CURRENT_SETTINGS, and the desktop's mode after the reset
# (smoke/modeset.c says how). On a display without such a pair, such as a
# hosted runner's, the program changes no mode, and the step prints the line
# that says so. The architecture does not matter: the code is on the unix
# side. The run sets real modes on the display: on a MacBook Pro's panel, ten
# sets and the reset, with the wineserver started for it, took at most 11.2
# seconds in three runs, and the limit of 34 is the shortest whole one past
# three times that.
check_modeset_runs() {
    local exe="$TMP_DIR/modeset-aarch64.exe" log="$TMP_DIR/modeset.log" want
    "$MINGW_DIR/bin/aarch64-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/modeset.c"
    time_mark "smoke: modeset.exe"
    echo "  Running modeset.exe with emulate_modeset off..."
    smoke_stop
    run_limited 34 "$log" "$@" WINE_COMPATDB='exe=*;emulate_modeset=false' "$WINE_DIR/bin/wine" "$exe"
    smoke_check "modeset.exe" 34 "$log"
    want="compatdb:   emulate_modeset = false, WINE_COMPATDB line 1"
    if ! tr -d '\r' <"$log" | grep -qxF "$want"; then
        echo "Error: compatdb.so did not print '$want' for modeset.exe"
        cat "$log"
        smoke_stop
        exit 1
    fi
    want="wine-build smoke test: aarch64 mode set done"
    if ! grep -qF "$want" "$log"; then
        echo "Error: modeset.exe did not print '$want'"
        cat "$log"
        smoke_stop
        exit 1
    fi
    grep -E '^wine-build smoke test: aarch64 mode set: ' "$log" \
        | sed 's/^wine-build smoke test: aarch64 mode set: /    /'
}

# check_registrymode_runs <env-command>...: build smoke/registrymode.c for
# aarch64 and run it in the booted throwaway prefix, with win32u's
# EmulateModeset off, through a WINE_COMPATDB rule that turns emulate_modeset
# off for every process, and then on, through the built-in rule, while
# smoke/hostmode.c switches the Mac's
# main display to a mode of another size and back, and in a second run to
# another rate and back, and exit with the logs unless the program reads the
# display's mode as the current and the registry mode (ENUM_CURRENT_SETTINGS
# and ENUM_REGISTRY_SETTINGS) at start and after each switch, in points
# (RetinaMode is off) and whole hertz. With EmulateModeset on, the bundle's
# default, a third run sets a smaller mode with CDS_FULLSCREEN first, which has to
# stay current while the registry mode follows the switch, and then resets it
# with ChangeDisplaySettingsEx(NULL), which has to give the mode switched to.
# Only explorer.exe, which runs as long as the program does, gets the Mac's
# display change events. A wineserver used to keep the mode it first saw as
# the registry mode, and with EmulateModeset on as the current one, so such a
# reset switched the display back. win32u reads EmulateModeset once per
# process and explorer.exe computes the desktop's modes when it starts, so the
# session is ended around each setting. A switch the
# display does not list or take skips its run (hostmode_start). Each run starts
# after the hostmode of the run before has set the original mode back. A run
# took 1.9 to 3.6 seconds on a MacBook Pro's panel. The display mode checks
# take about twice as long on a hosted runner, whose display switches modes
# too, so the limit of a run, and of the wait for each line of it, is 20
# seconds, about 3 times that. The program waits 5 seconds for each change of
# the modes before it says which one is missing.
check_registrymode_runs() {
    local emulate arg orig app host
    "$MINGW_DIR/bin/aarch64-w64-mingw32-clang" -O2 -o "$TMP_DIR/registrymode-aarch64.exe" \
        "$REPO_DIR/smoke/registrymode.c"
    HOSTMODE_PID=""
    for emulate in off on; do
        REGISTRYMODE_WINE=("$@")
        [ "$emulate" = on ] || REGISTRYMODE_WINE+=(WINE_COMPATDB='exe=*;emulate_modeset=false')
        REGISTRYMODE_EMULATE=$emulate
        smoke_stop
        for arg in "" --rate; do
            registrymode_start "follow$arg-$emulate" follow 2
            orig=$REGISTRYMODE_LINE
            if ! hostmode_start "registrymode$arg-$emulate" $arg; then
                registrymode_stop
                continue
            fi
            registrymode_original "$orig"
            host=$(hostmode_wine_mode "$HOSTMODE_SET")
            registrymode_check "change 1" "current $host, registry $host"
            hostmode_restore
            registrymode_check "change 2" "$orig"
            registrymode_end
        done
        [ "$emulate" = on ] || continue
        registrymode_start "fullscreen-$emulate" fullscreen
        orig=$REGISTRYMODE_LINE
        registrymode_line "app mode"
        app=${REGISTRYMODE_LINE%%,*}
        echo "    app mode: $REGISTRYMODE_LINE"
        if ! hostmode_start "registrymode-fullscreen-$emulate"; then
            registrymode_stop
            continue
        fi
        registrymode_original "$orig"
        host=$(hostmode_wine_mode "$HOSTMODE_SET")
        registrymode_check "change 1" "$app, registry $host"
        registrymode_check "reset" "current $host, registry $host"
        hostmode_restore
        registrymode_check "change 2" "$orig"
        registrymode_end
    done
    smoke_stop
}

# registrymode_start <name> <argument>...: start registrymode.exe with the
# arguments for check_registrymode_runs, in the background, logging to
# $TMP_DIR/registrymode-<name>.log, and wait for its start line. The program
# must not hold hostmode's input open, so the subshell closes descriptor 7.
registrymode_start() {
    REGISTRYMODE_LOG="$TMP_DIR/registrymode-$1.log"
    shift
    REGISTRYMODE_WHAT="registrymode.exe $* with EmulateModeset $REGISTRYMODE_EMULATE"
    time_mark "smoke: $REGISTRYMODE_WHAT"
    echo "  Running $REGISTRYMODE_WHAT across a change of the Mac's mode..."
    (
        exec 7>&-
        run_limited 20 "$REGISTRYMODE_LOG" "${REGISTRYMODE_WINE[@]}" "$WINE_DIR/bin/wine" \
            "$TMP_DIR/registrymode-aarch64.exe" "$@"
        exit "$RUN_STATUS"
    ) &
    REGISTRYMODE_PID=$!
    registrymode_line start
    echo "    start: $REGISTRYMODE_LINE"
}

# registrymode_line <what>: wait up to 20 seconds for the line of
# registrymode.exe that starts with <what>, and set REGISTRYMODE_LINE to the
# modes it gives ("current <mode>, registry <mode>"). Exit with the logs when
# the program ends or the time runs out first.
registrymode_line() {
    local prefix="wine-build smoke test: aarch64 registry mode: $1 current " line="" running=1
    for _ in $(seq 200); do
        kill -0 "$REGISTRYMODE_PID" 2>/dev/null || running=0
        line=$(complete_lines "$REGISTRYMODE_LOG" 2>/dev/null | grep -m1 "^$prefix" | tr -d '\r') || true
        [ -z "$line" ] && [ "$running" -eq 1 ] || break
        sleep 0.1
    done
    if [ -z "$line" ]; then
        hostmode_end
        echo "Error: $REGISTRYMODE_WHAT did not print its \"$1\" line"
        cat "$REGISTRYMODE_LOG"
        smoke_stop
        exit 1
    fi
    REGISTRYMODE_LINE="current ${line#"$prefix"}"
}

# registrymode_original <modes>: exit with the logs unless <modes>, the start
# line of registrymode.exe, gives the mode hostmode_start found the display
# in as both modes.
registrymode_original() {
    local mode
    mode=$(hostmode_wine_mode "$HOSTMODE_ORIGINAL")
    [ "$1" != "current $mode, registry $mode" ] || return 0
    hostmode_end
    echo "Error: $REGISTRYMODE_WHAT read \"$1\" at start, while the Mac's display was at $mode"
    cat "$REGISTRYMODE_LOG"
    smoke_stop
    exit 1
}

# registrymode_check <what> <modes>: wait for the <what> line of
# registrymode.exe and exit with the logs unless it gives <modes>.
registrymode_check() {
    registrymode_line "$1"
    echo "    $1: $REGISTRYMODE_LINE"
    [ "$REGISTRYMODE_LINE" != "$2" ] || return 0
    hostmode_end
    echo "Error: $REGISTRYMODE_WHAT read \"$REGISTRYMODE_LINE\" for \"$1\", not \"$2\";"
    echo "win32u has to take a change of the host's mode for a change of the registry mode,"
    echo "and of the current one unless a program's mode is in place"
    cat "$REGISTRYMODE_LOG"
    smoke_stop
    exit 1
}

# registrymode_end: wait for registrymode.exe and exit with its log unless it
# printed its done line and ended cleanly, and compatdb.so handed ntdll the
# emulate_modeset of the run: the WINE_COMPATDB rule's false or the built-in
# rule's true.
registrymode_end() {
    local want="compatdb:   emulate_modeset = true, built-in"
    [ "$REGISTRYMODE_EMULATE" = on ] || want="compatdb:   emulate_modeset = false, WINE_COMPATDB line 1"
    RUN_STATUS=0
    wait "$REGISTRYMODE_PID" || RUN_STATUS=$?
    smoke_check "$REGISTRYMODE_WHAT" 20 "$REGISTRYMODE_LOG"
    if ! tr -d '\r' <"$REGISTRYMODE_LOG" | grep -qxF "$want"; then
        echo "Error: compatdb.so did not print '$want' for $REGISTRYMODE_WHAT"
        cat "$REGISTRYMODE_LOG"
        smoke_stop
        exit 1
    fi
    if ! grep -q "^wine-build smoke test: aarch64 registry mode: done" "$REGISTRYMODE_LOG"; then
        echo "Error: $REGISTRYMODE_WHAT did not print its done line"
        cat "$REGISTRYMODE_LOG"
        smoke_stop
        exit 1
    fi
}

# registrymode_stop: end the session and with it registrymode.exe, which waits
# for a switch that hostmode_start skipped.
registrymode_stop() {
    smoke_stop
    wait "$REGISTRYMODE_PID" || true
}

# check_modeclip_runs <env-command>...: build smoke/modeclip.c for aarch64 and
# run it in the booted throwaway prefix with win32u's EmulateModeset on, the
# built-in emulate_modeset rule's value, and WINEDEBUG=trace+cursor, and exit
# with the log unless the Mac driver clipped
# the cursor to a rect between the program's "mode set" and "mode clip:
# foreground" lines, before the program sets a clip of its own: win32u has to
# clip the cursor to a fullscreen foreground window after a display mode
# change without a button press (smoke/modeclip.c says how). It does that
# only on a Mac with one monitor, so with more this check is left out and the
# step says so. The program
# itself fails unless GetCursorPos reads a cursor held at the clip's edges
# inside the clip and reads back each pixel SetCursorPos set, and, in a mode
# whose edges fall on half a raw pixel when the display lists one (1728x1080
# on a 1728x1117 display with RetinaMode off), unless the popup's window rect,
# GetClipCursor after a ClipCursor and these cursor checks give back what was
# set, row 0 and column 0 included; the step prints that mode, or the line
# that says the display lists none. It runs once
# changing the mode at once and once after the popup had the fullscreen clip
# of the desktop's mode; in both the request comes within win32u's guard
# second after the mode change's clip reset. The architecture does not
# matter: the code is on the unix side. explorer.exe computes the desktop's
# modes when it starts, so the session is ended before and after the runs. In
# the bundle step the run without settling, which starts explorer.exe, took
# 3.3 seconds and the other one 4.5; the limit of 14 is the shortest whole one
# past three times the longer.
check_modeclip_runs() {
    local exe="$TMP_DIR/modeclip-aarch64.exe" log settle want
    local range='/wine-build smoke test: aarch64 mode set/,/wine-build smoke test: aarch64 mode clip: foreground/p'
    "$MINGW_DIR/bin/aarch64-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/modeclip.c"
    smoke_stop
    for settle in 0 1500; do
        time_mark "smoke: modeclip.exe $settle"
        echo "  Running modeclip.exe with a settle time of $settle ms..."
        log="$TMP_DIR/modeclip-$settle.log"
        run_limited 14 "$log" "$@" WINEDEBUG=-all,trace+cursor "$WINE_DIR/bin/wine" "$exe" "$settle"
        smoke_check "modeclip.exe $settle" 14 "$log"
        want="wine-build smoke test: aarch64 mode clip done"
        if ! grep -qF "$want" "$log"; then
            echo "Error: modeclip.exe $settle did not print '$want'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        if grep -E '^wine-build smoke test: aarch64 mode clip: [0-9]+ monitors, no auto clip' "$log" \
            | sed 's/^wine-build smoke test: aarch64 mode clip: /    /' | grep .; then
            :
        elif ! sed -n "$range" "$log" | grep -q 'macdrv_ClipCursor (-*[0-9]'; then
            echo "Error: after the display mode change of modeclip.exe $settle, the Mac driver"
            echo "did not clip the cursor to a rect"
            cat "$log"
            smoke_stop
            exit 1
        fi
        sed -n "$range" "$log" | { grep -m1 'macdrv_ClipCursor (-*[0-9]' || true; } \
            | sed 's/^[0-9a-f]*:trace:cursor:/    /'
        # the half pixel part's mode, or why it was skipped
        grep -E '^wine-build smoke test: aarch64 mode clip: (half pixel mode [0-9]+x[0-9]+ on|no mode of)' "$log" \
            | sed 's/^wine-build smoke test: aarch64 mode clip: /    /'
    done
    smoke_stop
}

# check_ownedcover_run <env-command>...: build smoke/ownedcover.c for aarch64 and
# run it in the booted throwaway prefix with WINEDEBUG=trace+macdrv, through
# smoke/postinput.m, which makes it the active application and posts no input.
# Exit with the log if the Mac driver changed the Dock and menu bar over and
# over while a popup covered the screen whose owner reaches past it (mach9
# #741, smoke/ownedcover.c says how). The program itself fails when the popup
# does not stay where it put it. It covers the screen four times, and the
# number of _displayChanged lines of the popup says how often the Dock and menu
# bar changed each time. In three runs on a current Mac a driver with the fault
# had 96 to 126 of them each time, and one without it had 1; more than 10 fail.
# The step says that it checked nothing when the program did not become the
# active application, as without a user session, or could not set up its
# windows, as with more than one monitor. The architecture does not matter: the
# code is on the unix side. The program takes the focus and the screen and
# gives them back when it ends. Its fixed waits add up to 8.5 seconds; the
# limit of 30 leaves the rest to the start on a slow machine.
check_ownedcover_run() {
    local exe="$TMP_DIR/ownedcover-aarch64.exe" log="$TMP_DIR/ownedcover.log" counts count most=0
    "$MINGW_DIR/bin/aarch64-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/ownedcover.c"
    build_postinput
    time_mark "smoke: ownedcover.exe"
    echo "  Running ownedcover.exe..."
    run_limited 30 "$log" "$TMP_DIR/postinput" --activate "$@" WINEDEBUG=-all,trace+macdrv "$WINE_DIR/bin/wine" "$exe"
    smoke_check "ownedcover.exe" 30 "$log"
    if grep -o 'owned cover: not set up: .*' "$log" | sed 's/^/    /' | grep .; then
        return 0
    fi
    if ! grep -qF "wine-build smoke test: aarch64 owned cover: done" "$log"; then
        echo "Error: ownedcover.exe did not print 'owned cover: done'"
        cat "$log"
        smoke_stop
        exit 1
    fi
    counts=$(tr -d '\r' <"$log" | awk '
        /owned cover: full screen, window / { window = $NF "/"; count = 0 }
        window != "" && /_displayChanged/ && index($0, "win " window) { count++ }
        /owned cover: leaving/ { print count; window = "" }')
    for count in $counts; do
        [ "$count" -le "$most" ] || most=$count
    done
    if [ "$most" -eq 0 ]; then
        echo "    Not checked: ownedcover.exe was not the active application."
        { grep "^postinput: " "$log" || true; } | sed 's/^/    /'
        return 0
    fi
    if [ "$most" -gt 10 ]; then
        echo "Error: the screen changed $most times for the popup of ownedcover.exe, which covers it:"
        echo "the Mac driver goes on showing and hiding the Dock and menu bar. The start of its trace:"
        { grep -E 'owned cover|_displayChanged|windowDidMove' "$log" || true; } | sed -n '1,60p'
        smoke_stop
        exit 1
    fi
    echo "    changes of the screen for the popup, each time:" $counts
}

# check_sourcelink_runs <env-command>...: build smoke/sourcelink.c for aarch64,
# run it in the booted throwaway prefix and exit with the log unless it prints
# "source link: done": once the registry link of display source 0 leads to the
# key of another display and the source has the position it had beside that
# display, writing the sources again has to put both right, and the monitors
# have to stay as they were. A reset also has to drop the mode of a display
# that is not attached (smoke/sourcelink.c says more). The program needs
# emulate_modeset, whose built-in rule is on, and with it the host's display
# mode stays as it is. The architecture does not matter: the code is on the
# unix side. The session is ended before and after the run. The program starts
# itself three more times and changes the emulated mode several times: 15 runs,
# each with the wineserver and explorer.exe started for it, took 2.0 to 2.6
# seconds on a current Mac. A hosted runner takes up to 4 times as long, and
# the limit of 32 seconds is three times that.
check_sourcelink_runs() {
    local exe="$TMP_DIR/sourcelink-aarch64.exe" log="$TMP_DIR/sourcelink.log"
    "$MINGW_DIR/bin/aarch64-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/sourcelink.c" -ladvapi32 -luser32
    smoke_stop
    time_mark "smoke: sourcelink.exe"
    echo "  Running sourcelink.exe..."
    run_limited 32 "$log" "$@" "$WINE_DIR/bin/wine" "$exe"
    smoke_check "sourcelink.exe" 32 "$log"
    if ! grep -qF "wine-build smoke test: aarch64 source link: done" "$log"; then
        echo "Error: sourcelink.exe did not print 'source link: done'"
        cat "$log"
        smoke_stop
        exit 1
    fi
    grep "^wine-build smoke test: aarch64 source link: monitors " "$log" \
        | sed 's/^wine-build smoke test: aarch64 source link: /    /'
    smoke_stop
}

# check_colorkey_run <env-command>...: build smoke/colorkey.c for aarch64 and
# run it in the booted throwaway prefix with win32u's EmulateModeset on, the
# built-in emulate_modeset rule's value, through smoke/wincapture.c, which
# check_otherwindow_runs built. The program shows a layered window in an
# emulated 640x480 mode, so win32u scales it, with a red left half, a blue
# right half and red as the color key. Exit with the log unless the capture
# shows nothing in the left half and blue in the right one: win32u used to
# pass the key of a scaled window on with red and blue swapped. Without the
# Screen Recording permission there is no capture, and the step says so. The
# architecture does not matter: the code is on the unix side. explorer.exe
# computes the desktop's modes when it starts, so the session is ended before
# and after the run. A clean run takes about 2 seconds, more when it starts
# explorer.exe; the limit of 20 leaves room for a loaded machine.
check_colorkey_run() {
    local exe="$TMP_DIR/colorkey-aarch64.exe" log="$TMP_DIR/colorkey.log" quit="$TMP_DIR/colorkey.quit"
    local left right r g b
    "$MINGW_DIR/bin/aarch64-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/colorkey.c" -lgdi32
    smoke_stop
    rm -f "$quit"
    time_mark "smoke: colorkey.exe"
    echo "  Running colorkey.exe..."
    run_limited 20 "$log" "$TMP_DIR/wincapture" "$TMP_DIR/colorkey.png" "$quit" \
        "$@" "$WINE_DIR/bin/wine" "$exe" "Z:${quit//\//\\}"
    smoke_check "colorkey.exe" 20 "$log"
    if ! grep -q "wine-build smoke test: aarch64 colorkey ok" "$log"; then
        echo "Error: colorkey.exe did not print 'colorkey ok'"
        cat "$log"
        smoke_stop
        exit 1
    fi
    if grep -qx "wincapture: no screen capture access" "$log"; then
        echo "    Not checked which half of the window is transparent: no Screen Recording"
        echo "    permission for the app that runs this step."
        smoke_stop
        return 0
    fi
    left=$(grep "^wincapture: left " "$log") || left=""
    right=$(grep "^wincapture: right " "$log") || right=""
    read -r r g b <<<"${right#wincapture: right }"
    if [ "$left" != "wincapture: left 0 0 0" ] || [ -z "$right" ] \
        || [ "$b" -lt 200 ] || [ "$r" -gt 160 ] || [ "$g" -gt 160 ]; then
        echo "Error: colorkey.exe: the capture does not show a transparent left half and a blue"
        echo "right one: ${left:-no color}, ${right:-no color}"
        cat "$log"
        smoke_stop
        exit 1
    fi
    grep "^wincapture: " "$log" | sed 's/^/    /'
    smoke_stop
}

# check_layers_runs <env-command>...: build smoke/layers.c for aarch64 and run
# it in the booted throwaway prefix through smoke/surfaces.c, with OpenGL on
# Zink and with Direct3D 11 on DXMT, and exit with the log if the program has
# more than 5 IOSurfaces more after 25 windows or swap chains than after 5. The
# drivers kept the Metal layer of each, with a surface, until the thread ended,
# which adds 20; without that the count changes by one at most. The
# architecture does not matter: the code is on the unix side. Without a Metal 4
# GPU (METAL4=0, see metal4_probe) neither runs. A clean run takes about 4
# seconds, and surfaces counts for up to 5 more while there are too many; the
# limit of 20 is about twice both.
check_layers_runs() {
    local exe="$TMP_DIR/layers-aarch64.exe" api log first last room=5
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping the layers.exe runs: Zink and DXMT need a Metal 4 GPU."
        return 0
    fi
    "$MINGW_DIR/bin/aarch64-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/layers.c" \
        -ld3d11 -ldxgi -ldxguid -lopengl32 -lgdi32
    xcrun clang -O2 -o "$TMP_DIR/surfaces" "$REPO_DIR/smoke/surfaces.c"
    for api in opengl d3d11; do
        log="$TMP_DIR/layers-$api.log"
        time_mark "smoke: layers.exe $api"
        echo "  Running layers.exe with $api..."
        run_limited 20 "$log" "$@" "$TMP_DIR/surfaces" "$room" "$WINE_DIR/bin/wine" "$exe" "$api"
        smoke_check "layers.exe with $api" 20 "$log"
        [ "$api" != opengl ] || check_egl_used "layers.exe with $api" "$log"
        first=$(sed -n 's/^surfaces: \([0-9]*\) after .*/\1/p' "$log" | sed -n 1p)
        last=$(sed -n 's/^surfaces: \([0-9]*\) after .*/\1/p' "$log" | sed -n 2p)
        if ! grep -q "wine-build smoke test: aarch64 layers ok" "$log" || [ -z "$last" ] || [ "${first:-0}" -eq 0 ]; then
            echo "Error: layers.exe with $api did not print two counts above 0 and 'layers ok'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        if [ $((last - first)) -gt "$room" ]; then
            echo "Error: layers.exe with $api has $first IOSurfaces after 5 windows or swap chains and"
            echo "$last after 25: their Metal layers stay"
            cat "$log"
            smoke_stop
            exit 1
        fi
        echo "    $api: $first IOSurfaces after 5, $last after 25"
    done
}

# build_postinput: build smoke/postinput.m, which gives a program input with
# posted events, unless an earlier check did.
build_postinput() {
    [ -x "$TMP_DIR/postinput" ] ||
        xcrun clang -fobjc-arc -O2 -framework Cocoa -framework GameController -o "$TMP_DIR/postinput" "$REPO_DIR/smoke/postinput.m"
}

# no_post_access <log>: whether postinput left its program out because the app
# that runs this step lacks the Accessibility permission; say so.
no_post_access() {
    grep -qx "postinput: no access to post events" "$1" || return 1
    echo "    Not run: no Accessibility permission for the app that runs this step."
}

# check_sizing_run <env-command>...: build smoke/sizing.c for aarch64 and run
# it in the booted throwaway prefix through smoke/postinput.m, which drags an
# edge of its window that nothing covers with posted mouse events. The program
# renders with OpenGL in a second thread, and for each WM_SIZING waits for that
# thread's next frames. Exit with the log unless each wait ended: winemac used
# to send WM_SIZING with a lock held that presenting takes, so the program hung
# for as long as it waited. Posting events needs the Accessibility permission
# of the app that runs this step; without it, and without Zink (ZINK_GL), the
# run is left out, and the step says so. The architecture does not matter: the
# code is on the unix side. The program takes the focus and the pointer for
# about two seconds. A clean run takes about 5; the limit of 40 covers the 15
# for which the program waits for a resize on a loaded machine.
check_sizing_run() {
    local exe="$TMP_DIR/sizing-aarch64.exe" log="$TMP_DIR/sizing.log"
    if [ "$ZINK_GL" -eq 0 ]; then
        echo "  Skipping sizing.exe: OpenGL on Zink needs a Metal 4 GPU."
        return 0
    fi
    "$MINGW_DIR/bin/aarch64-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/sizing.c" -lgdi32 -lopengl32
    build_postinput
    time_mark "smoke: sizing.exe"
    echo "  Running sizing.exe..."
    run_limited 40 "$log" "$TMP_DIR/postinput" "$@" "$WINE_DIR/bin/wine" "$exe"
    no_post_access "$log" && return 0
    smoke_check "sizing.exe" 40 "$log"
    if ! grep -q "wine-build smoke test: aarch64 sizing ok" "$log"; then
        echo "Error: sizing.exe did not print 'sizing ok'"
        cat "$log"
        smoke_stop
        exit 1
    fi
    grep "WM_SIZING, longest wait" "$log" | sed 's/^/    /'
}

# check_rawmotion_run <env-command>...: build smoke/rawmotion.c for aarch64 and
# run it in the booted throwaway prefix through smoke/postinput.m, which moves
# the pointer over its window with posted events, clicks and turns the wheel.
# Exit with the log unless the raw input is what was posted: winemac used to
# drop the raw motion of posted events while GameController reports a mouse
# (mach9 #551). A hand on the mouse or another program that takes the focus
# changes the result, so a failed run prints its log and is repeated once. Left
# out without the Accessibility permission, like sizing.exe, and without a Metal
# 4 GPU, as on CI's virtual machines, like the other programs that need posted
# input. The program takes the focus and the pointer for about two seconds. A
# clean run takes about 5; the limit of 30 covers the 12 for which the program
# waits for input on a loaded machine.
check_rawmotion_run() {
    local exe="$TMP_DIR/rawmotion-aarch64.exe" log="$TMP_DIR/rawmotion.log" try
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping rawmotion.exe: posted input is checked only on a Mac with a Metal 4 GPU."
        return 0
    fi
    "$MINGW_DIR/bin/aarch64-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/rawmotion.c"
    build_postinput
    time_mark "smoke: rawmotion.exe"
    echo "  Running rawmotion.exe..."
    for try in 1 2; do
        run_limited 30 "$log" "$TMP_DIR/postinput" "$@" "$WINE_DIR/bin/wine" "$exe"
        no_post_access "$log" && return 0
        [ "$RUN_STATUS" -eq 0 ] && break
        [ "$try" -eq 2 ] && break
        echo "    The first run failed (status $RUN_STATUS), running it once more. Its log:"
        sed 's/^/    /' "$log"
    done
    smoke_check "rawmotion.exe" 30 "$log"
    if ! grep -q "wine-build smoke test: aarch64 rawmotion ok" "$log"; then
        echo "Error: rawmotion.exe did not print 'rawmotion ok'"
        cat "$log"
        smoke_stop
        exit 1
    fi
    grep "rawmotion: " "$log" | sed 's/^/    /'
}

# check_capturekeys_runs <env-command>...: build smoke/capturekeys.c for aarch64
# and run it twice in the booted throwaway prefix, with compatdb's
# vulkan_capture, through smoke/postinput.m, which presses Ctrl+Shift+P. Exit
# with the log unless each run records one capture and, in the run whose one
# thread presents and handles the messages while postinput drags an edge of the
# window, no window procedure runs inside vkQueuePresentKHR (mach9 #639). In the
# other run a thread without a window presents. Left out without the
# Accessibility permission, like sizing.exe, and without a Metal 4 GPU. The
# programs take the focus and the pointer for about six seconds. The clean runs
# take about 8 and 5; the limit of 40 covers the waits of a loaded machine.
check_capturekeys_runs() {
    local exe="$TMP_DIR/capturekeys.exe" log mode
    local headers="$MESA_BUILD_DIR/vulkan-headers-install/include"
    if [ "$METAL4" -eq 0 ]; then
        echo "  Skipping capturekeys.exe: it needs a KosmicKrisp device."
        return 0
    fi
    if [ ! -f "$headers/vulkan/vulkan_core.h" ]; then
        echo "Error: no Vulkan headers in $headers for smoke/capturekeys.c; bin/build-mesa.sh installs them"
        smoke_stop
        exit 1
    fi
    "$MINGW_DIR/bin/aarch64-w64-mingw32-clang" -O2 -I "$headers" -o "$exe" "$REPO_DIR/smoke/capturekeys.c"
    build_postinput
    for mode in window thread; do
        log="$TMP_DIR/capturekeys-$mode.log"
        time_mark "smoke: capturekeys.exe $mode"
        echo "  Running capturekeys.exe $mode..."
        run_limited 40 "$log" "$TMP_DIR/postinput" "$@" \
            WINE_COMPATDB='exe=capturekeys.exe;vulkan_capture=true' "$WINE_DIR/bin/wine" "$exe" "$mode"
        no_post_access "$log" && return 0
        smoke_check "capturekeys.exe $mode" 40 "$log"
        if ! grep -q "wine-build smoke test: aarch64 capturekeys $mode ok" "$log"; then
            echo "Error: capturekeys.exe did not print 'capturekeys $mode ok'"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "capturekeys: " "$log" | sed 's/^/    /'
    done
}

# wineserver_clients: print the pids of the processes connected to the
# throwaway prefix's wineserver, one per line. The wineserver is the process
# that has the lock file in the prefix's server directory open, and a client
# has a unix socket whose peer is one of the wineserver's, so processes of
# other prefixes are left out. For a client that connected through the socket
# file, lsof shows the peer only on the client's side.
wineserver_clients() {
    local lock server
    lock=$(perl -e 'printf "/private/tmp/.wine-%d/server-%x-%x/lock", $<, (stat shift)[0, 1]' "$TMP_DIR/prefix")
    server=$(lsof -w -t -- "$lock" || true)
    [ -n "$server" ] || return 0
    lsof -w -U -Fpdn | perl -e '
        my $server = shift;
        my ($pid, $addr, %own, %peer, @all);
        while (<STDIN>) {
            $pid = $1 if /^p(\d+)$/;
            if (/^d(0x[0-9a-f]+)$/) {
                $addr = $1;
                $own{$addr} = 1 if $pid == $server;
            }
            if (/^n->(0x[0-9a-f]+)$/) {
                $peer{$1} = 1 if $pid == $server;
                push @all, [$pid, $addr, $1];
            }
        }
        my %client = map { $_->[0] => 1 } grep { $own{$_->[2]} || $peer{$_->[1]} } @all;
        delete $client{$server};
        print "$_\n" for sort { $a <=> $b } keys %client;
    ' "$server"
}

# check_serverkill_runs <env-command>...: build smoke/waits.c for each arch of
# SMOKE_PE_ARCHS and leave the programs waiting in the throwaway prefix, once
# with msync and once with WINEMSYNC=0, each time in a session of its own.
# Then send the prefix's wineserver a SIGKILL and exit unless every process
# of the session is gone within a second: its threads sleep where they do not
# notice the end of the wineserver, so ntdll has to watch for it. wineserver
# -k9 signals the process that holds the lock of this prefix's server
# directory. The first program's start includes that of the session's
# services.
check_serverkill_runs() {
    local arch exe log mode started pids left tries setting
    for arch in $SMOKE_PE_ARCHS; do
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$TMP_DIR/waits-$arch.exe" "$REPO_DIR/smoke/waits.c"
    done
    for mode in on off; do
        setting=WINEMSYNC=1
        [ "$mode" = on ] || setting=WINEMSYNC=0
        smoke_stop
        "$@" "$WINE_DIR/bin/wineserver" -w
        time_mark "smoke: a killed wineserver, msync $mode"
        echo "  Killing the wineserver under waiting programs, msync $mode..."
        : > "$TMP_DIR/serverkill-$mode.log"
        for arch in $SMOKE_PE_ARCHS; do
            exe="$TMP_DIR/waits-$arch.exe"
            log="$TMP_DIR/serverkill-$mode-$arch.log"
            "$@" "$setting" "$WINE_DIR/bin/wine" "$exe" > "$log" 2>&1 &
            tries=0
            until grep -q "wine-build smoke test: $arch waits for ever" "$log"; do
                tries=$((tries + 1))
                if [ "$tries" -gt 200 ]; then
                    echo "Error: waits.exe for $arch did not start within 20 seconds"
                    cat "$log"
                    smoke_stop
                    exit 1
                fi
                sleep 0.1
            done
            cat "$log" >> "$TMP_DIR/serverkill-$mode.log"
        done
        log="$TMP_DIR/serverkill-$mode.log"
        started=off
        ! grep -qF "msync: up and running." "$log" || started=on
        if [ "$started" != "$mode" ]; then
            echo "Error: the session does not run with msync $mode"
            cat "$log"
            smoke_stop
            exit 1
        fi
        pids=$(wineserver_clients | tr '\n' ',' | sed 's/,$//')
        for arch in $SMOKE_PE_ARCHS; do
            if ! ps -o comm= -p "${pids:-0}" | grep -q "waits-$arch.exe"; then
                echo "Error: waits.exe for $arch is not among the clients of the wineserver: ${pids:-none}"
                smoke_stop
                exit 1
            fi
        done
        "$@" "$WINE_DIR/bin/wineserver" -k9
        tries=0
        # A process that only waits for its parent to collect it is gone.
        while left=$(ps -o pid=,stat=,comm= -p "$pids" | awk '$2 !~ /^Z/') && [ -n "$left" ]; do
            tries=$((tries + 1))
            [ "$tries" -le 20 ] || break
            sleep 0.05
        done
        if [ -n "$left" ]; then
            echo "Error: these processes outlived their wineserver by a second, msync $mode:"
            echo "$left"
            echo "$left" | awk '{ print $1 }' | xargs kill -9
            exit 1
        fi
        echo "    $(echo "$pids" | tr ',' '\n' | wc -l | tr -d ' ') processes ended with it"
    done
}

# linger_status <what> <log>: after a run_limited of linger.exe or of
# unixcall.exe linger, exit with the log unless wine returned with the
# program's 42 and Wine had FreeType.
linger_status() {
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: $1 did not exit within its limit"
    elif [ "$RUN_STATUS" -ne 42 ]; then
        echo "Error: $1 returned $RUN_STATUS, not the program's 42"
    else
        check_freetype "$1" "$2"
        return 0
    fi
    cat "$2"
    smoke_stop
    exit 1
}

# check_wgl_runs <env-command>...: build smoke/wgl.c for each arch of
# SMOKE_PE_ARCHS and run it in the booted throwaway prefix (run_wgl). It
# opens a window and creates a legacy, a 4.x core and a compatibility
# context, each of which must clear, read back and swap, and whose renderer
# must contain the string it is given. <env-command> drops the caller's
# WINE_COMPATDB, so compatdb's built-in opengl rule decides: it asks
# winemac.drv for Mesa's EGL, which runs on Zink when a GPU supports the
# Metal 4 family (ZINK_GL, set in smoke_test), and gives no OpenGL at all
# otherwise, since winemac.drv does not fall back from EGL.
# With Zink each arch runs by default, where the renderer must be Zink and
# the compatdb log must show the rule's opengl=egl. Without Zink it runs by
# default once to show that EGL is still the default there and gets no
# context (check_wgl_no_egl). Then, with an accelerated OpenGL renderer
# (gl_probe), each arch runs with a WINE_COMPATDB rule for wgl.exe with
# opengl=cgl, which wins over the built-in rule, where the renderer must be
# Apple's.
# The x86_64 program also runs with a rule that sets opengl=egl, which must
# give it Zink, or no OpenGL without Zink, as the built-in rule does, and
# with one that sets opengl=default, which must reset the built-in rule and
# give it Apple's OpenGL, as upstream Wine does: winemac.drv logs the unset
# value (-1) it got. Without an accelerated Apple renderer that run is
# skipped.
check_wgl_runs() {
    local arch exe
    for arch in $SMOKE_PE_ARCHS; do
        exe="$TMP_DIR/wgl-$arch.exe"
        "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/wgl.c" \
            -lopengl32 -lgdi32
        if [ "$ZINK_GL" -eq 1 ]; then
            run_wgl "$arch" "$exe" zink default "compatdb: .*opengl = egl, built-in\$" "" "$@"
        else
            check_wgl_no_egl "$arch" "$exe" default "compatdb: .*opengl = egl, built-in\$" "$@"
        fi
        if [ "$ACCEL_GL" -eq 1 ]; then
            run_wgl "$arch" "$exe" Apple cgl "compatdb: .*opengl = cgl, WINE_COMPATDB line 1\$" "" \
                "$@" WINE_COMPATDB="exe=$(basename "$exe");opengl=cgl"
        fi
    done
    if [ "$ACCEL_GL" -eq 0 ]; then
        echo "  No wgl.exe run on Apple's OpenGL: no accelerated OpenGL renderer."
    fi
    exe="$TMP_DIR/wgl-x86_64.exe"
    if [ "$ZINK_GL" -eq 1 ]; then
        run_wgl x86_64 "$exe" zink opengl=egl "compatdb: .*opengl = egl, WINE_COMPATDB line 1\$" "" \
            "$@" WINE_COMPATDB="exe=$(basename "$exe");opengl=egl"
    else
        check_wgl_no_egl x86_64 "$exe" opengl=egl "compatdb: .*opengl = egl, WINE_COMPATDB line 1\$" \
            "$@" WINE_COMPATDB="exe=$(basename "$exe");opengl=egl"
    fi
    if [ "$ACCEL_GL" -eq 1 ]; then
        run_wgl x86_64 "$exe" Apple opengl=default \
            "compatdb: .*opengl = unset (upstream: Apple's OpenGL), reset by WINE_COMPATDB line 1\$" \
            "trace:wgl:macdrv_OpenGLInit using Apple OpenGL (compatdb value -1)\$" \
            "$@" WINE_COMPATDB="exe=$(basename "$exe");opengl=default"
    else
        echo "  Skipping wgl.exe for x86_64 (opengl=default): no accelerated Apple OpenGL renderer."
    fi
}

# check_wgl_no_egl <arch> <exe> <name> <line> <env-command>...: on a Mac
# without Zink, run the wgl.exe <exe> for <arch> under <env-command>, as the
# run <name>, and exit unless compatdb.so handed opengl=egl to it with the
# line <line>, which names its source, winemac.drv said that EGL did not
# start and OpenGL is disabled, and wgl.exe found no pixel format (exit
# status 2, FAIL_PIXEL_FORMAT in smoke/wgl.c) after its window came up. Any
# other failure, the window included, fails the step. With nothing chosen,
# that shows EGL is the default there too, and that the cgl runs get Apple's
# renderer only because their rule asks for it.
check_wgl_no_egl() {
    local arch="$1" exe="$2" name="$3" line="$4" log
    shift 4
    time_mark "smoke: wgl.exe $arch ($name, egl without Zink)"
    echo "  Running wgl.exe for $arch ($name), which must get no OpenGL without Zink..."
    log="$TMP_DIR/wgl-$arch-$name-no-zink.log"
    run_limited 120 "$log" "$@" WINEDEBUG=-all,err+winediag "$WINE_DIR/bin/wine" "$exe"
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: wgl.exe for $arch ($name) did not exit within 120 seconds"
    elif ! grep -q "$line" "$log"; then
        echo "Error: compatdb.so did not hand opengl=egl to wgl.exe for $arch ($name) with"
        echo "the line '$line'"
    elif ! grep -q "err:winediag:.*compatdb asks for Mesa's EGL, but .*; OpenGL is disabled" "$log"; then
        echo "Error: winemac.drv did not say that Mesa's EGL failed and OpenGL is disabled in"
        echo "wgl.exe for $arch ($name) with opengl=egl"
    elif [ "$RUN_STATUS" -ne 2 ] || ! grep -q "wine-build smoke test: $arch no pixel format" "$log"; then
        echo "Error: wgl.exe for $arch ($name) with opengl=egl and no OpenGL did not stop at"
        echo "its pixel format (status $RUN_STATUS, not 2)"
    else
        check_freetype "wgl.exe for $arch ($name)" "$log"
        check_rules_read "wgl.exe for $arch ($name)" "$log"
        echo "    opengl=egl from compatdb, and no OpenGL (status $RUN_STATUS)."
        return 0
    fi
    cat "$log"
    smoke_stop
    exit 1
}

# run_wgl <arch> <exe> <renderer> <name> <line> <trace> <env-command>...:
# run the wgl.exe <exe> for <arch> under <env-command>, as the run <name>,
# and exit unless it ran cleanly with every context on a renderer
# containing <renderer>, compatdb.so read its rules without a warning and
# logged a line that matches <line>, the opengl it handed to winemac.drv
# with its source, and, unless <trace> is empty, winemac.drv logged a line
# that matches <trace> (with wgl's trace on; its other trace lines are left
# out of the log). A run on Zink must also show that Mesa's EGL started.
run_wgl() {
    local arch="$1" exe="$2" want="$3" name="$4" line="$5" trace="$6" log debug check
    shift 6
    time_mark "smoke: wgl.exe $arch ($name)"
    echo "  Running wgl.exe for $arch ($name), which must get the $want renderer..."
    log="$TMP_DIR/wgl-$arch-$name.log"
    debug=-all,err+winediag,err+wgl
    if [ -n "$trace" ]; then
        debug+=",trace+wgl"
    fi
    run_limited 120 "$log.full" "$@" WINEDEBUG="$debug" "$WINE_DIR/bin/wine" "$exe" "$want"
    awk '!/:trace:wgl:/ || /:trace:wgl:macdrv_OpenGLInit /' "$log.full" >"$log"
    if [ "$want" = zink ]; then
        check_no_egl_failure "wgl.exe for $arch ($name)" "$log"
    fi
    smoke_check "wgl.exe for $arch ($name)" 120 "$log"
    check_rules_read "wgl.exe for $arch ($name)" "$log"
    for check in "$line" "$trace" "wine-build smoke test: $arch OpenGL contexts work"; do
        if [ -n "$check" ] && ! grep -q "$check" "$log"; then
            echo "Error: wgl.exe for $arch ($name) did not print '$check'"
            cat "$log"
            smoke_stop
            exit 1
        fi
    done
    grep "wine-build smoke test: $arch .*\(GL_RENDERER\|GL_VERSION\|swap interval\)" "$log" \
        | sed 's/^/    /'
}

# check_glclientptr_runs <env-command>...: on a Mac with Zink (ZINK_GL),
# build smoke/glclientptr.c for i686 and run it in the booted throwaway
# prefix with the built-in rules, once with a second thread that deletes a
# context of the share group (mach9 #271) and once with one that exits with
# it current (mach9 #272). Only Zink offers client pointers and only a 32-bit
# process uses them, so there is no other arch and no run without Zink.
check_glclientptr_runs() {
    local exe="$TMP_DIR/glclientptr-i686.exe"
    if [ "$ZINK_GL" -eq 0 ]; then
        echo "  Skipping glclientptr.exe: no Zink on this Mac."
        return 0
    fi
    "$MINGW_DIR/bin/i686-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/glclientptr.c" \
        -lopengl32 -lgdi32
    check_glclientptr_mode delete "deletes a context" "$@"
    check_glclientptr_mode exit "exits with a context current" "$@"
}

# check_glclientptr_mode <mode> <what the second thread does> <env-command>...:
# run glclientptr.exe in <mode> and exit unless it ran cleanly on Zink
# through EGL, opengl32 mapped its buffers through client pointer ranges, the
# release of every range freed the range of the unmapped buffer, and the
# mapped buffer kept its memory and data. The run has opengl32's trace on for
# the line that shows a range; its pixel format and extension lines are left
# out of the log. A clean run of the delete mode took at most 2.3 seconds; the
# limit is about three times that.
check_glclientptr_mode() {
    local mode="$1" does="$2" exe="$TMP_DIR/glclientptr-i686.exe" what log want
    shift 2
    what="glclientptr.exe $mode for i686"
    log="$TMP_DIR/glclientptr-$mode-i686.log"
    time_mark "smoke: glclientptr.exe $mode i686"
    echo "  Running glclientptr.exe $mode for i686..."
    run_limited 7 "$log.full" "$@" WINEDEBUG=-all,err+winediag,err+wgl,trace+opengl \
        "$WINE_DIR/bin/wine" "$exe" zink "$mode"
    grep -v -e ":trace:opengl:wgl" -e ":trace:opengl:init_client_context" "$log.full" \
        > "$log" || true
    check_egl_used "$what" "$log"
    smoke_check "$what" 7 "$log"
    check_rules_read "$what" "$log"
    want="wine-build smoke test: i686 when another thread $does, an unmapped client pointer buffer loses its range and a mapped one keeps its memory"
    if ! grep -q ":trace:opengl:map_buffer_client_pointer Allocated Wow64 client pointer range" "$log"; then
        echo "Error: $what mapped its buffers without a client pointer range"
    elif ! grep -qF "$want" "$log"; then
        echo "Error: $what did not print '$want'"
    else
        echo "    $want"
        return 0
    fi
    cat "$log"
    smoke_stop
    exit 1
}

# metal4_probe: set METAL4 to 1 when this Mac has a Metal device that
# supports MTLGPUFamilyMetal4, the only kind KosmicKrisp uses, and to 0 when
# it has none, such as a virtual machine's paravirtual GPU. METAL_DEVICES
# gets what smoke/metal4.m printed: the device KosmicKrisp would take, or
# every device there is. Without one, the smoke test cannot check what needs
# a Vulkan device, and says so. Only the hardware decides this; nothing
# skips those checks on a Mac that has such a device.
metal4_probe() {
    local status=0
    xcrun clang -O2 -fobjc-arc -framework Foundation -framework Metal \
        -o "$TMP_DIR/metal4" "$REPO_DIR/smoke/metal4.m"
    METAL_DEVICES=$("$TMP_DIR/metal4") || status=$?
    case "$status" in
        0) METAL4=1 ;;
        1) METAL4=0 ;;
        *) echo "Error: smoke/metal4.m failed (status $status)"; exit 1 ;;
    esac
}

# gl_probe: set ACCEL_GL to 1 when this Mac has an accelerated OpenGL
# renderer for the main display, the only kind winemac.drv asks for, and to
# 0 when it has none, such as a virtual machine whose only renderer is
# Apple's software one. GL_RENDERERS gets what smoke/opengl.m printed: the
# renderer winemac.drv would get, or every renderer of the main display.
# Without one, wined3d cannot run on OpenGL, and the smoke test says so.
# Only the hardware decides this, independently of metal4_probe; nothing
# skips the OpenGL check on a Mac that has such a renderer.
gl_probe() {
    local status=0
    xcrun clang -O2 -fobjc-arc -framework Foundation -framework CoreGraphics -framework OpenGL \
        -o "$TMP_DIR/opengl" "$REPO_DIR/smoke/opengl.m"
    GL_RENDERERS=$("$TMP_DIR/opengl") || status=$?
    case "$status" in
        0) ACCEL_GL=1 ;;
        1) ACCEL_GL=0 ;;
        *) echo "Error: smoke/opengl.m failed (status $status)"; exit 1 ;;
    esac
}

# check_realloc_probe [<probe>]: exit unless dyld applies the interposers of
# wine.app's winerealloc.dylib in a Wine process with 4K pages and the kernel
# still refuses to grow a mapping in place there, which is why wine.app has
# the library (internals.md, loader app). With WINE_REALLOC_PROBE set, the
# library makes the loader, once it has 4K pages, grow a block past 2 MB
# through libmalloc's binding to realloc, which dyld patches, and try the
# kernel call, print both results and exit before ntdll loads, so the prefix
# it names stays empty. <probe>, "simulate-fixed", tests this check against a
# kernel that grows the mapping.
check_realloc_probe() {
    local log="$TMP_DIR/realloc-probe.log" kr applied
    run_limited 30 "$log" env WINEPREFIX="$TMP_DIR/realloc-probe-prefix" \
        WINE_REALLOC_PROBE="${1:-1}" "$WINE_DIR/bin/wine"
    applied=$(sed -n 's/^winerealloc: interposers \([a-z ]*\): .*/\1/p' "$log")
    kr=$(sed -n 's/^winerealloc: mach_vm_reallocate with 4K pages: \([0-9-]*\) .*/\1/p' "$log")
    if [ "$RUN_STATUS" -ne 0 ] || [ -z "$applied" ] || [ -z "$kr" ]; then
        echo "Error: the realloc probe of wine.app's winerealloc.dylib failed (status $RUN_STATUS):"
        cat "$log"
        exit 1
    fi
    if [ "$applied" != applied ]; then
        echo "Error: the realloc interposer wine.app/Contents/Frameworks/winerealloc.dylib is"
        echo "linked but not applied: dyld did not patch realloc in a Wine process."
        cat "$log"
        exit 1
    fi
    echo "  dyld applies the realloc interposers of winerealloc.dylib."
    case "$kr" in
        46)
            echo "  The kernel still does not grow a mapping in place with 4K pages"
            echo "  (mach_vm_reallocate: KERN_NOT_SUPPORTED): wine.app needs winerealloc.dylib."
            ;;
        0)
            echo "Error: the kernel now grows a block of over 2 MB in place in a process with"
            echo "4K pages (mach_vm_reallocate returned KERN_SUCCESS). The realloc interposer"
            echo "wine.app/Contents/Frameworks/winerealloc.dylib (loader/realloc.c in Wine) and"
            echo "the loader's link to it can be removed."
            exit 1
            ;;
        *)
            echo "Error: mach_vm_reallocate in a process with 4K pages returned $kr, neither"
            echo "KERN_NOT_SUPPORTED nor KERN_SUCCESS:"
            cat "$log"
            exit 1
            ;;
    esac
}

# check_exec_path_runs <env-command>...: run cmd.exe through bin/wine in the
# booted throwaway prefix under the host program smoke/exepath.c, which
# prints the executable path the kernel holds for the process, and exit with
# the log unless the process kept the bin/wine path and the executable there
# embeds wine.app's Info.plist. macOS takes the process's bundle from that
# path, unresolved: a process an app execs through its copy of bin/wine that
# moved into wine.app would leave the app's launch record for wine.app's and
# get a Dock tile of its own. Outside a bundle the process takes the
# Info.plist embedded in the loader, so it has the identity and Metal
# compiler cache of the processes that run from wine.app.
check_exec_path_runs() {
    local log="$TMP_DIR/exepath.log" want="$WINE_DIR/bin/wine" path
    xcrun clang -O2 -o "$TMP_DIR/exepath" "$REPO_DIR/smoke/exepath.c"
    time_mark "smoke: exec path"
    echo "  Checking the path a process started through bin/wine runs from..."
    run_limited 120 "$log" "$@" "$TMP_DIR/exepath" "$want" cmd /c exit
    smoke_check "cmd.exe under exepath" 120 "$log"
    path=$(sed -n 's/^exec path: //p' "$log" | tail -n 1)
    case "$path" in
        "$want") ;;
        */wine.app/*)
            echo "Error: a process started through bin/wine runs from wine.app ('$path'),"
            echo "not from $want: the loader's exec with 4K pages went to its resolved path"
            cat "$log"
            smoke_stop
            exit 1
            ;;
        *)
            echo "Error: a process started through bin/wine runs from '$path', not $want"
            cat "$log"
            smoke_stop
            exit 1
            ;;
    esac
    if ! check_embedded_info_plist "$path" "$APP_DIR/Contents/Info.plist"; then
        cat "$log"
        smoke_stop
        exit 1
    fi
    echo "    $path"
}

# smoke_check <what> <seconds> <log>: after run_limited, exit with the log
# unless the run ended cleanly and Wine had FreeType (check_freetype).
smoke_check() {
    if [ "$RUN_STATUS" -eq 142 ]; then
        echo "Error: $1 did not exit within $2 seconds"
    elif [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: $1 failed under the bundled wine (status $RUN_STATUS)"
    else
        check_freetype "$1" "$3"
        return 0
    fi
    cat "$3"
    smoke_stop
    exit 1
}

# check_freetype <what> <log>: exit with the log if Wine said in it that it
# cannot load FreeType. win32u then runs without it, with no TrueType fonts,
# and the program itself still succeeds, so its status shows nothing. Wine
# prints the message whatever WINEDEBUG says.
check_freetype() {
    if grep -F "Wine cannot find the FreeType font library" "$2" >/dev/null; then
        echo "Error: $1 ran without FreeType: Wine could not load the bundled libfreetype"
    else
        return 0
    fi
    cat "$2"
    smoke_stop
    exit 1
}

# check_egl_used <what> <log>: on a Mac with Zink (ZINK_GL), for a run that
# gets the built-in opengl rule, exit with the log unless compatdb.so
# handed over opengl=egl and winemac.drv did not say that Mesa's EGL failed
# to start. winemac.drv does not fall back to Apple's OpenGL from EGL, so a
# run whose EGL failed gets no OpenGL, and the failing context alone does not
# say why; that line names the cause (check_no_egl_failure). Without Zink
# the line is expected (check_wgl_no_egl), so nothing is checked there.
check_egl_used() {
    [ "$ZINK_GL" -eq 1 ] || return 0
    check_no_egl_failure "$1" "$2"
    if ! grep -q "compatdb: .*opengl = egl, built-in$" "$2"; then
        echo "Error: compatdb.so did not hand opengl=egl to $1"
        cat "$2"
        smoke_stop
        exit 1
    fi
}

# check_no_egl_failure <what> <log>: for a run that must get Zink through
# Mesa's EGL, exit with the log if winemac.drv said in it that EGL did not
# start.
check_no_egl_failure() {
    if grep -qF "compatdb asks for Mesa's EGL, but " "$2"; then
        echo "Error: $1 must run on Zink through Mesa's EGL, but winemac.drv could not start it:"
        grep -F "compatdb asks for Mesa's EGL, but " "$2"
        cat "$2"
        smoke_stop
        exit 1
    fi
}

# check_new_prefix <prefix> <c-drive> <boot-log> <env-command>...: exit unless
# the boot of the new <prefix> made its drives, the system directories of
# C:\windows, which is in the directory <c-drive>, and a service. When
# wineboot cannot start services.exe, the files are there and no service is,
# and the program of the boot still returns its own status.
check_new_prefix() {
    local prefix="$1" drive="$2" boot_log="$3" path log="$TMP_DIR/new-prefix.log"
    shift 3
    for path in "$prefix/dosdevices/c:" "$prefix/dosdevices/z:" \
        "$drive/windows/system32/ntdll.dll" "$drive/windows/syswow64/ntdll.dll"; do
        if [ ! -e "$path" ]; then
            echo "Error: the prefix boot did not make $path"
            cat "$boot_log"
            smoke_stop
            exit 1
        fi
    done
    run_limited 120 "$log" "$@" "$WINE_DIR/bin/wine" reg query \
        'HKLM\System\CurrentControlSet\Services\PlugPlay' /v ImagePath
    smoke_check "reading a service of the new prefix (reg query)" 120 "$log"
}

# check_c_drive_elsewhere <env-command>...: boot a prefix of its own whose
# dosdevices/c: points to an empty directory outside it, and exit unless that
# directory gets the C: drive (check_new_prefix) and the prefix no drive_c.
# A start while that directory is missing has to fail (check_no_c_drive), before
# the boot and after it, and the prefix has to work once the directory is back.
# Each session is stopped here, and by smoke_stop when a check fails.
check_c_drive_elsewhere() {
    local prefix="$TMP_DIR/c-drive-prefix" drive="$TMP_DIR/c-drive" log="$TMP_DIR/c-drive.log"
    time_mark "smoke: prefix with its C: drive elsewhere"
    echo "  Booting a prefix whose dosdevices/c: points to an empty directory..."
    mkdir -p "$prefix/dosdevices"
    ln -s "$drive" "$prefix/dosdevices/c:"
    ln -s / "$prefix/dosdevices/z:"
    check_no_c_drive "a new prefix" "$prefix" "$drive" "$@"
    mkdir "$drive"
    run_limited 600 "$log" "$@" WINEPREFIX="$prefix" "$WINE_DIR/bin/wine" cmd /c exit
    smoke_check "the boot of a prefix with its C: drive elsewhere (cmd /c exit)" 600 "$log"
    check_new_prefix "$prefix" "$drive" "$log" "$@" WINEPREFIX="$prefix"
    if [ -e "$prefix/drive_c" ]; then
        echo "Error: a prefix whose dosdevices/c: points elsewhere got a drive_c"
        smoke_stop
        exit 1
    fi
    WINEPREFIX="$prefix" "$WINE_DIR/bin/wineserver" -k 2>/dev/null || true
    mv "$drive" "$drive.away"
    check_no_c_drive "an existing prefix" "$prefix" "$drive" "$@"
    mv "$drive.away" "$drive"
    run_limited 120 "$log" "$@" WINEPREFIX="$prefix" "$WINE_DIR/bin/wine" cmd /c exit
    smoke_check "a program after the C: drive is back (cmd /c exit)" 120 "$log"
    WINEPREFIX="$prefix" "$WINE_DIR/bin/wineserver" -k 2>/dev/null || true
}

# check_service_repair <env-command>...: make a prefix whose first boot cannot
# run services.exe, which gives it its files and no services, and exit unless a
# normal start installs the services that the prefix of
# check_c_drive_elsewhere has, without a file of wine.inf that can't be copied,
# and the start after that one does not update the prefix again.
check_service_repair() {
    local prefix="$TMP_DIR/no-services-prefix" log="$TMP_DIR/service-repair.log" missing
    time_mark "smoke: prefix without services"
    echo "  Starting a prefix that has no services..."
    mkdir -p "$prefix"
    run_limited 600 "$log" "$@" WINEPREFIX="$prefix" WINEDLLOVERRIDES=services.exe=d \
        "$WINE_DIR/bin/wine" cmd /c exit
    smoke_check "the boot of a prefix without services.exe (cmd /c exit)" 600 "$log"
    WINEPREFIX="$prefix" "$WINE_DIR/bin/wineserver" -k 2>/dev/null || true
    list_services "$TMP_DIR/c-drive-prefix" >"$TMP_DIR/services-expected"
    list_services "$prefix" >"$TMP_DIR/services"
    if [ ! -s "$TMP_DIR/services-expected" ] || [ -s "$TMP_DIR/services" ]; then
        echo "Error: a prefix must have services, and none after a boot without services.exe:"
        cat "$TMP_DIR/services-expected" "$TMP_DIR/services" "$log"
        smoke_stop
        exit 1
    fi
    run_limited 600 "$log" "$@" WINEPREFIX="$prefix" WINEDEBUG=-all,+wineboot,err+setupapi \
        "$WINE_DIR/bin/wine" cmd /c exit
    smoke_check "the start of a prefix without services (cmd /c exit)" 600 "$log"
    WINEPREFIX="$prefix" "$WINE_DIR/bin/wineserver" -k 2>/dev/null || true
    if ! grep -qF "has been updated" "$log"; then
        echo "Error: the start of a prefix without services did not report that it updated it:"
        cat "$log"
        smoke_stop
        exit 1
    fi
    if grep -F "copy error" "$log"; then
        echo "Error: the update of a prefix could not copy a file of wine.inf"
        smoke_stop
        exit 1
    fi
    list_services "$prefix" >"$TMP_DIR/services"
    missing="$(comm -23 "$TMP_DIR/services-expected" "$TMP_DIR/services")"
    if [ -n "$missing" ]; then
        echo "Error: the start of a prefix without services did not install these:"
        echo "$missing"
        cat "$log"
        smoke_stop
        exit 1
    fi
    run_limited 120 "$log" "$@" WINEPREFIX="$prefix" WINEDEBUG=-all,+wineboot \
        "$WINE_DIR/bin/wine" cmd /c exit
    smoke_check "the second start of the repaired prefix (cmd /c exit)" 120 "$log"
    WINEPREFIX="$prefix" "$WINE_DIR/bin/wineserver" -k 2>/dev/null || true
    if grep -qF "has been updated" "$log"; then
        echo "Error: the second start of the repaired prefix updated it again:"
        cat "$log"
        smoke_stop
        exit 1
    fi
}

# check_wineboot_services <env-command>...: run `wineboot -i` as the first
# program of a session, in the prefix of check_c_drive_elsewhere, and exit
# unless the session gets one services.exe. ntdll runs `wineboot --init` before
# that program, and a second services.exe makes the start of a service wait 10
# seconds. compatdb.so names every process it loads into in the log.
check_wineboot_services() {
    local prefix="$TMP_DIR/c-drive-prefix" log="$TMP_DIR/wineboot-services.log" count
    time_mark "smoke: wineboot -i"
    echo "  Running wineboot -i as the first program of a session..."
    run_limited 120 "$log" "$@" WINEPREFIX="$prefix" "$WINE_DIR/bin/wine" wineboot -i
    smoke_check "wineboot -i" 120 "$log"
    WINEPREFIX="$prefix" "$WINE_DIR/bin/wineserver" -k 2>/dev/null || true
    count="$(grep -c "^compatdb: services\.exe " "$log" || true)"
    if [ "$count" -ne 1 ]; then
        echo "Error: a session that starts with wineboot -i must get one services.exe, not $count:"
        cat "$log"
        smoke_stop
        exit 1
    fi
}

# list_services <prefix>: the sorted names of the services in the prefix's
# registry file. Its wineserver writes the file when it stops.
list_services() {
    sed -n 's/^\[System\\\\ControlSet001\\\\Services\\\\\([^]\\]*\)\].*/\1/p' "$1/system.reg" | sort
}

# check_no_c_drive <what> <prefix> <c-drive> <env-command>...: exit unless a
# program in <prefix>, whose dosdevices/c: points to the missing directory
# <c-drive>, ends with an error that names both. It would otherwise set up a
# prefix without a C: drive, which does not end.
check_no_c_drive() {
    local what="$1" prefix="$2" drive="$3" log="$TMP_DIR/no-c-drive.log"
    shift 3
    run_limited 60 "$log" "$@" WINEPREFIX="$prefix" "$WINE_DIR/bin/wine" cmd /c exit
    if [ "$RUN_STATUS" -eq 0 ] || [ "$RUN_STATUS" -eq 142 ] ||
        ! grep -qF "dosdevices/c:' points to '$drive'" "$log"; then
        echo "Error: a program in $what whose C: drive is missing must end with an error that"
        echo "names it (status $RUN_STATUS):"
        cat "$log"
        smoke_stop
        exit 1
    fi
}

# smoke_stop: stop the wineservers of the throwaway prefixes: the main one is
# persistent, and the ones of check_c_drive_elsewhere, check_service_repair and
# check_native_dotnet_kept stay while a program of their prefix hangs.
smoke_stop() {
    local prefix
    for prefix in "$TMP_DIR/prefix" "$TMP_DIR/c-drive-prefix" "$TMP_DIR/no-services-prefix" \
        "$TMP_DIR/dotnet-prefix"; do
        if [ -d "$prefix" ]; then
            WINEPREFIX="$prefix" "$WINE_DIR/bin/wineserver" -k 2>/dev/null || true
        fi
    done
}

# check_tree_loads <arch> <env-command>...: build smoke/hello.c for <arch>
# (x86_64, i686 or aarch64) and run it in the booted throwaway prefix once per
# value of the keys dxgi (DXGI_VALUES), d3d9 and d3d8 whose trees have modules
# for it, with a WINE_COMPATDB rule that gives the program that value, and exit
# unless compatdb.so reports the value and the program loads every module of
# its trees but nvngx.dll and nvapi64.dll, plus the other family's
# d3d9.dll or dxgi.dll. This is what proves the default-dir placeholders let
# each tree's modules into a process of that arch, for x86_64 and aarch64 (a
# native ARM64 program) through the hybrid placeholders of every 64-bit name
# (Step 4, the markers). Every value of dxgi gets a second run that must fail to
# load d3d12.dll (check_no_d3d12): one without D3D12 for the arch as it is,
# and one with D3D12 with the rule that hides it from a game.
# <env-command> is the env invocation the runs start with; the rule is
# appended to it.
check_tree_loads() {
    local arch="$1" dir=i386-windows exe log family impl impls other tree trees d3d12 names f want
    shift
    [ "$arch" = i686 ] || dir="$PE64_DIR"
    exe="$TMP_DIR/trees-$arch.exe"
    "$MINGW_DIR/bin/$arch-w64-mingw32-clang" -O2 -o "$exe" "$REPO_DIR/smoke/hello.c"
    for family in dxgi d3d9 d3d8; do
        if [ "$family" = d3d9 ]; then other=dxgi.dll; else other=d3d9.dll; fi
        if [ "$family" = dxgi ]; then impls=$DXGI_VALUES; else impls=$(family_impls "$family"); fi
        for impl in $impls; do
            trees="$family/$impl"
            [ "$family" != dxgi ] || trees=$(dxgi_trees "$impl" "$dir")
            names=()
            d3d12=0
            for f in $(for tree in $trees; do ls "$WINE_DIR/lib/wine/$tree/$dir" 2>/dev/null; done | sort -u); do
                # They refuse to start without the nvext the run does not
                # set; check_nvext_runs loads them with and without.
                case "$f" in
                    nvngx.dll|nvapi64.dll) continue ;;
                    d3d12.dll) d3d12=1 ;;
                esac
                names+=("$f")
            done
            [ "${#names[@]}" -gt 0 ] || continue
            names+=("$other")
            time_mark "smoke: $arch on $family/$impl"
            log="$TMP_DIR/trees-$arch-$family-$impl.log"
            run_limited 120 "$log" "$@" \
                WINE_COMPATDB="exe=$(basename "$exe");$family=$impl" \
                "$WINE_DIR/bin/wine" "$exe" "${names[@]}"
            smoke_check "the $arch program with $family=$impl" 120 "$log"
            check_rules_read "the $arch program with $family=$impl" "$log"
            # The source must be the run's rule, so a run that asks for the
            # value a built-in rule gives anyway still shows the rule applied.
            for want in "compatdb: .*$family = $impl (from .*), WINE_COMPATDB line 1\$" \
                        "wine-build smoke test: $arch loads ${names[*]}"; do
                if ! grep -q "$want" "$log"; then
                    echo "Error: the $arch program with $family=$impl did not print '$want'"
                    cat "$log"
                    smoke_stop
                    exit 1
                fi
            done
            echo "    $arch, $family=$impl: loads ${names[*]}"
            # A value without D3D12 (wined3d, and every one for i686, as
            # D3D12 is 64-bit only) must not reach another tree's: the default
            # dir has only the marker of the 64-bit d3d12.dll, which Wine does
            # not load as a module, and none for i386. With D3D12, the recipe
            # that hides it from one game (compatdb-core's recipes) must
            # disable it through compatdb's load-order hook and leave the
            # tree's dxgi.dll alone.
            [ "$family" = dxgi ] || continue
            if [ "$d3d12" -eq 1 ]; then
                check_no_d3d12 "$arch" "$exe" "$family=$impl;dll_overrides=d3d12,d3d12core=" \
                    "$family=$impl with d3d12 and d3d12core disabled" "$@"
            else
                check_no_d3d12 "$arch" "$exe" "$family=$impl" "$family=$impl" "$@"
            fi
        done
    done
}

# check_no_d3d12 <arch> <exe> <settings> <label> <env-command>...:
# run the hello.exe <exe> for <arch> with a WINE_COMPATDB rule for it made of
# <settings>, loading dxgi.dll and d3d12.dll, and exit unless dxgi.dll loads
# and d3d12.dll fails with 126 (ERROR_MOD_NOT_FOUND), which is what both a
# missing module and a disabled one give.
check_no_d3d12() {
    local arch="$1" exe="$2" settings="$3" label="$4" log want
    shift 4
    time_mark "smoke: $arch without d3d12 ($label)"
    log="$TMP_DIR/trees-$arch-no-d3d12-${settings%%;*}.log"
    log="${log//=/-}"
    run_limited 120 "$log" "$@" \
        WINE_COMPATDB="exe=$(basename "$exe");$settings" \
        "$WINE_DIR/bin/wine" "$exe" dxgi.dll d3d12.dll
    smoke_check "the $arch program loading d3d12.dll ($label)" 120 "$log"
    check_rules_read "the $arch program loading d3d12.dll ($label)" "$log"
    want="wine-build smoke test: $arch cannot load d3d12.dll, error 126[^0-9]*\$"
    if ! grep -q "$want" "$log" || grep -q "cannot load dxgi.dll" "$log"; then
        echo "Error: the $arch program ($label) did not load dxgi.dll and fail to load"
        echo "d3d12.dll with error 126"
        cat "$log"
        smoke_stop
        exit 1
    fi
    echo "    $arch, $label: dxgi.dll loads, d3d12.dll does not (error 126)"
}

# check_default_resets <env-command>...: run the hello.exe smoke_test built
# for x86_64 and aarch64 in the booted throwaway prefix with a WINE_COMPATDB
# rule that sets dxgi, d3d9, wined3d and nvext to default, and exit unless
# compatdb.so logs each of the four as unset and reset by that rule, which
# overrides the built-in rules for dxgi and d3d9, and the program gets its
# dxgi.dll and d3d9.dll from the wined3d trees: they load wined3d.dll and
# neither winemetal.dll nor mtld3d.dll, which only the dxmt and mtld3d trees
# have, and those two fail with error 126 (ERROR_MOD_NOT_FOUND) when the
# aarch64 program asks for them. hello.exe runs took at most 0.3 seconds; the limit
# is 10 seconds.
check_default_resets() {
    local arch exe log rule dlls want wants
    for arch in x86_64 aarch64; do
        exe="$TMP_DIR/hello-$arch.exe"
        log="$TMP_DIR/hello-$arch-defaults.log"
        rule="dxgi=default;d3d9=default;wined3d=default;nvext=default"
        wants=("compatdb:  *dxgi = wined3d (from [^)]*), unset (upstream: wined3d), reset by WINE_COMPATDB line 1\$"
               "compatdb:  *d3d9 = wined3d (from [^)]*), unset (upstream: wined3d), reset by WINE_COMPATDB line 1\$"
               "compatdb:  *wined3d = unset (upstream: .*), reset by WINE_COMPATDB line 1\$"
               "compatdb:  *nvext = unset (upstream: .*), reset by WINE_COMPATDB line 1\$"
               "trace:loaddll:.* Loaded L\".*wined3d\\.dll\" at ")
        if [ "$arch" = aarch64 ]; then
            dlls=(dxgi.dll winemetal.dll d3d9.dll mtld3d.dll)
            wants+=("wine-build smoke test: $arch cannot load winemetal.dll, error 126[^0-9]*\$"
                    "wine-build smoke test: $arch cannot load mtld3d.dll, error 126[^0-9]*\$")
        else
            dlls=(dxgi.dll d3d9.dll)
            wants+=("wine-build smoke test: $arch loads dxgi.dll d3d9.dll[^a-z0-9]*\$")
        fi
        time_mark "smoke: hello.exe $arch ($rule)"
        echo "  Running hello.exe for $arch ($rule)..."
        run_limited 10 "$log" "$@" WINEDEBUG=-all,+loaddll WINE_COMPATDB="exe=${exe##*/};$rule" \
            "$WINE_DIR/bin/wine" "$exe" "${dlls[@]}"
        smoke_check "hello.exe for $arch ($rule)" 10 "$log"
        check_rules_read "hello.exe for $arch ($rule)" "$log"
        for want in "${wants[@]}"; do
            if ! grep -q "$want" "$log"; then
                echo "Error: hello.exe for $arch ($rule) did not print '$want'"
                cat "$log"
                smoke_stop
                exit 1
            fi
        done
        if grep -q "trace:loaddll:.* Loaded L\".*\(mtld3d\|winemetal\)\.dll\" at " "$log"; then
            echo "Error: hello.exe for $arch ($rule) loaded mtld3d.dll or winemetal.dll, which only"
            echo "the trees it was reset from have"
            cat "$log"
            smoke_stop
            exit 1
        fi
        if grep -q "cannot load \(dxgi\|d3d9\)\.dll" "$log"; then
            echo "Error: hello.exe for $arch ($rule) could not load dxgi.dll or d3d9.dll"
            cat "$log"
            smoke_stop
            exit 1
        fi
        grep "wine-build smoke test: $arch \|compatdb:  *\(dxgi\|d3d9\|wined3d\|nvext\) = " "$log" \
            | sed 's/^/    /'
    done
}

# check_dist_licenses <dist> <script> <component>...: exit unless <script>
# staged the licence texts of each <component> in <dist>/share/licenses/,
# which Step 4c installs. A dist staged before its script did so has none.
check_dist_licenses() {
    local dist="$1" script="$2" c
    shift 2
    for c in "$@"; do
        if [ -z "$(find "$dist/share/licenses/$c" -type f -size +0 2>/dev/null)" ]; then
            echo "Error: $dist has no licences in share/licenses/$c (run $script)"
            exit 1
        fi
    done
}

# check_fex_build: exit unless build-fex.sh staged all of FEX in FEX_DIST
# from the commit FEX_REF (fex-src.ref unless the environment sets it) names
# now: the COMMIT it wrote last. Needs the network, to resolve a branch or
# tag.
check_fex_build() {
    local f built want from
    built=$(cat "$FEX_DIST/COMMIT" 2>/dev/null) || {
        echo "Error: $FEX_DIST has no COMMIT; build-fex.sh has not staged it (run build-wine.sh)"
        exit 1
    }
    want=$(src_ref_commit "$FEX_REF" "$FEX_REPO")
    from=$(ref_source FEX_REF fex-src.ref)
    if [ -z "$want" ]; then
        echo "Error: cannot resolve $from ($FEX_REF) in $FEX_REPO"
        exit 1
    fi
    if [ "$built" != "$want" ]; then
        echo "Error: FEX was built from $built, but $from now names $want"
        echo "(run build-fex.sh)"
        exit 1
    fi
    for f in "$PE64_DIR/libwow64fex.dll" "$PE64_DIR/libarm64ecfex.dll" \
             "$UNIX_DIR/libwow64fex.so" "$UNIX_DIR/libarm64ecfex.so"; do
        if [ ! -f "$FEX_DIST/$f" ]; then
            echo "Error: no $f in $FEX_DIST (run build-fex.sh)"
            exit 1
        fi
    done
    check_dist_licenses "$FEX_DIST" build-fex.sh fex
    echo "  FEX: $built"
}

# check_mesa_build: exit unless build-mesa.sh staged the Vulkan loader,
# KosmicKrisp and EGL with Zink completely, Mesa from the commit MESA_REF
# (mesa-src.ref unless the environment sets it) names now and the loader
# from the pinned one, and set MESA_GALLIUM to the name of the gallium
# library libEGL.1.dylib loads, which carries Mesa's version. Needs the
# network, to resolve a branch or tag.
check_mesa_build() {
    local f built want from lib
    local gallium=()
    built=$(cat "$MESA_DIST/COMMIT" 2>/dev/null) || {
        echo "Error: $MESA_DIST has no COMMIT; build-mesa.sh has not staged it (run build-wine.sh)"
        exit 1
    }
    want=$(src_ref_commit "$MESA_REF" "$MESA_REPO")
    from=$(ref_source MESA_REF mesa-src.ref)
    if [ -z "$want" ]; then
        echo "Error: cannot resolve $from ($MESA_REF) in $MESA_REPO"
        exit 1
    fi
    if [ "$built" != "$want" ]; then
        echo "Error: Mesa was built from $built, but $from now names $want"
        echo "(run build-mesa.sh)"
        exit 1
    fi
    if [ "$(cat "$MESA_DIST/LOADER_COMMIT" 2>/dev/null)" != "$VULKAN_LOADER_GIT_COMMIT" ]; then
        echo "Error: the Vulkan loader in $MESA_DIST was not built from $VULKAN_LOADER_GIT_COMMIT (run build-mesa.sh)"
        exit 1
    fi
    for f in lib/libvulkan.1.dylib lib/libvulkan_kosmickrisp.dylib lib/libEGL.1.dylib \
             share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json; do
        if [ ! -f "$MESA_DIST/$f" ]; then
            echo "Error: no $f in $MESA_DIST (run build-mesa.sh)"
            exit 1
        fi
    done
    for lib in "$MESA_DIST"/lib/libgallium-*.dylib; do
        [ -f "$lib" ] && gallium+=("$(basename "$lib")")
    done
    if [ ${#gallium[@]} -ne 1 ]; then
        echo "Error: $MESA_DIST/lib has ${#gallium[@]} libgallium-*.dylib, not one (run build-mesa.sh)"
        exit 1
    fi
    MESA_GALLIUM=${gallium[0]}
    check_dist_licenses "$MESA_DIST" build-mesa.sh mesa vulkan-loader vulkan-headers
    echo "  Mesa: $built, Vulkan loader $VULKAN_LOADER_GIT_TAG, $MESA_GALLIUM"
}

# check_gstreamer_build: exit unless build-gstreamer.sh staged GStreamer
# completely from the commits redist.env pins: the COMMIT it wrote last and
# its FFMPEG_COMMIT, and the libraries and plugins Wine's media code needs
# first, its licences and the wraps of NOTICE_WRAPS, and that
# winegstreamer.so was built against this dist. Set
# GST_LIBGSTREAMER to the file name of libgstreamer-1.0, which
# carries its version.
check_gstreamer_build() {
    local f built
    built=$(cat "$GSTREAMER_DIST/COMMIT" 2>/dev/null) || {
        echo "Error: $GSTREAMER_DIST has no COMMIT; build-gstreamer.sh has not staged it (run build-wine.sh)"
        exit 1
    }
    if [ "$built" != "$GSTREAMER_GIT_COMMIT" ]; then
        echo "Error: GStreamer was built from $built, but redist.env pins $GSTREAMER_GIT_COMMIT"
        echo "(run build-gstreamer.sh)"
        exit 1
    fi
    if [ "$(cat "$GSTREAMER_DIST/FFMPEG_COMMIT" 2>/dev/null)" != "$GSTREAMER_FFMPEG_GIT_COMMIT" ]; then
        echo "Error: GStreamer's FFmpeg in $GSTREAMER_DIST was not built from $GSTREAMER_FFMPEG_GIT_COMMIT"
        echo "(run build-gstreamer.sh)"
        exit 1
    fi
    if [ ! -L "$GSTREAMER_DIST/lib/libgstreamer-1.0.dylib" ]; then
        echo "Error: no lib/libgstreamer-1.0.dylib in $GSTREAMER_DIST (run build-gstreamer.sh)"
        exit 1
    fi
    # build-wine.sh records the KEY of the dist winegstreamer.so was last
    # compiled and linked against; a dist built again on its own since then
    # does not match the module.
    if [ "$(cat "$BUILD_DIR/.gstreamer-key" 2>/dev/null)" != "$(cat "$GSTREAMER_DIST/KEY" 2>/dev/null)" ]; then
        echo "Error: winegstreamer.so in $BUILD_DIR was not built against the GStreamer now in"
        echo "$GSTREAMER_DIST (run build-wine.sh)"
        exit 1
    fi
    GST_LIBGSTREAMER=$(readlink "$GSTREAMER_DIST/lib/libgstreamer-1.0.dylib")
    for f in "lib/$GST_LIBGSTREAMER" lib/gstreamer-1.0/libgstcoreelements.dylib \
             lib/gstreamer-1.0/libgstplayback.dylib lib/gstreamer-1.0/libgstasf.dylib \
             lib/gstreamer-1.0/libgstlibav.dylib; do
        if [ ! -f "$GSTREAMER_DIST/$f" ]; then
            echo "Error: no $f in $GSTREAMER_DIST (run build-gstreamer.sh)"
            exit 1
        fi
    done
    check_dist_licenses "$GSTREAMER_DIST" build-gstreamer.sh gstreamer
    # The source notice names the tarball of each of these wraps.
    while IFS=: read -r f _; do
        if [ -z "$(wrap_value "$GSTREAMER_DIST/wraps/$f.wrap" source_url 2>/dev/null)" ] ||
           [ -z "$(wrap_value "$GSTREAMER_DIST/wraps/$f.wrap" source_hash 2>/dev/null)" ]; then
            echo "Error: $GSTREAMER_DIST has no wraps/$f.wrap with its source_url and source_hash"
            echo "(run build-gstreamer.sh)"
            exit 1
        fi
    done <<< "$NOTICE_WRAPS"
    echo "  GStreamer: $GSTREAMER_GIT_TAG ($built), FFmpeg $GSTREAMER_FFMPEG_GIT_COMMIT"
}

# macho_deps_in_bundle <file>...: report every dependency of the Mach-O
# files outside /usr/lib and /System/Library that does not name a file
# inside the bundle, and set LEAKED=1. An @loader_path dependency is read
# against the directory of the file, an @rpath one through the file's
# @loader_path LC_RPATH entries.
macho_deps_in_bundle() {
    local f dep rp dir found
    for f in "$@"; do
        for dep in $(otool -L "$f" | tail -n +2 | awk '{print $1}'); do
            found=0
            case "$dep" in
                /usr/lib/*|/System/Library/*) continue ;;
                @loader_path/*)
                    dir=$(dirname "$f")
                    if [ -f "$dir/${dep#@loader_path/}" ] && dir_in_bundle "$(dirname "$dir/${dep#@loader_path/}")"; then
                        found=1
                    fi
                    ;;
                @rpath/*)
                    [ "${dep#@rpath/}" = "$(basename "$f")" ] && continue
                    while IFS= read -r rp; do
                        case "$rp" in
                            @loader_path|@loader_path/*)
                                dir="$(dirname "$f")${rp#@loader_path}"
                                if dir_in_bundle "$dir" && [ -f "$dir/${dep#@rpath/}" ]; then
                                    found=1
                                    break
                                fi
                                ;;
                        esac
                    done < <(rpath_entries "$f")
                    ;;
            esac
            if [ "$found" -eq 0 ]; then
                echo "  ERROR: ${f#"$WINE_DIR"/} loads $dep, which names no file inside the bundle"
                LEAKED=1
            fi
        done
    done
}

# check_gstreamer: exit unless winegstreamer.so, GStreamer's libraries in
# lib/external and its plugins load only system libraries and files inside
# the bundle, winegstreamer.so loads libgstreamer-1.0 from lib/external, and
# every plugin still has a valid signature, which Step 3 does not renew.
check_gstreamer() {
    local f bad=0
    LEAKED=0
    macho_deps_in_bundle "$unixdir/winegstreamer.so" "$EXT_DIR"/*.dylib "$EXT_DIR"/gstreamer-1.0/*.dylib
    if [ "$LEAKED" -ne 0 ]; then
        echo "Error: GStreamer's dependencies do not all resolve inside the bundle"
        exit 1
    fi
    if ! otool -L "$unixdir/winegstreamer.so" | awk '{print $1}' \
        | grep -xF "@loader_path/../../external/$GST_LIBGSTREAMER" >/dev/null; then
        echo "Error: $UNIX_DIR/winegstreamer.so does not load @loader_path/../../external/$GST_LIBGSTREAMER"
        exit 1
    fi
    for f in "$EXT_DIR"/gstreamer-1.0/*.dylib; do
        if ! codesign --verify "$f" 2>/dev/null; then
            echo "  ERROR: lib/external/gstreamer-1.0/$(basename "$f") has no valid signature"
            bad=1
        fi
    done
    if [ "$bad" -ne 0 ]; then
        echo "Error: GStreamer plugins without a valid signature do not load"
        exit 1
    fi
    echo "  winegstreamer.so, GStreamer's libraries and its $(ls "$EXT_DIR"/gstreamer-1.0/*.dylib | wc -l | tr -d ' ') plugins load from the system and the bundle only."
}

# check_vulkan: exit unless the bundle's Vulkan hangs together: the driver
# manifest names the bundled KosmicKrisp by a path that resolves from its
# directory, the loader and the driver export their entry points, and ntdll
# points the loader at the manifest's directory (it names VK_DRIVER_FILES).
check_vulkan() {
    local icd lib f sym
    icd="$WINE_DIR/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json"
    lib=$(plutil -extract ICD.library_path raw -o - "$icd" 2>/dev/null) || {
        echo "Error: share/vulkan/icd.d/$(basename "$icd") is missing or has no ICD.library_path"
        exit 1
    }
    case "$lib" in
        /*) echo "Error: $(basename "$icd") names the driver by the absolute path $lib"; exit 1 ;;
    esac
    if [ ! -f "$(dirname "$icd")/$lib" ]; then
        echo "Error: $(basename "$icd") names $lib, which does not resolve from share/vulkan/icd.d"
        exit 1
    fi
    for f in libvulkan.1.dylib:_vkGetInstanceProcAddr libvulkan.1.dylib:_vkCreateMetalSurfaceEXT \
             libvulkan_kosmickrisp.dylib:_vk_icdGetInstanceProcAddr; do
        sym=${f#*:}
        if ! nm -gU "$EXT_DIR/${f%%:*}" 2>/dev/null | awk '{print $NF}' | grep -xF "$sym" >/dev/null; then
            echo "Error: lib/external/${f%%:*} does not export $sym"
            exit 1
        fi
    done
    if ! grep -qaF VK_DRIVER_FILES "$unixdir/ntdll.so"; then
        echo "Error: $UNIX_DIR/ntdll.so does not name VK_DRIVER_FILES; the Wine tree is missing"
        echo "the ntdll change that points the Vulkan loader at share/vulkan/icd.d"
        exit 1
    fi
    echo "  The Vulkan manifest names lib/external/$(basename "$lib"), and ntdll sets VK_DRIVER_FILES."
}

# check_capture_layer: exit unless the bundle's Vulkan loader lists
# GFXReconstruct's capture layer from share/vulkan/explicit_layer.d, the
# directory compatdb's vulkan_capture adds with VK_ADD_LAYER_PATH, and the
# manifest names the layer by a path that resolves from its directory. The
# loader refuses a manifest whose keys it does not expect in their order and
# leaves the layer out without an error, so only the listing shows it. The
# listing runs with VK_LAYER_PATH, which limits the search for explicit
# layers to that directory, so a layer of the same name elsewhere on the Mac,
# such as a Vulkan SDK's, cannot stand in for it. It needs no driver, so
# this runs on a Mac without a Metal 4 GPU too. The program comes from
# smoke/vklayers.c.
check_capture_layer() {
    local dir="$WINE_DIR/share/vulkan/explicit_layer.d" log="$TMP_DIR/vklayers.log" lib
    local layer=VK_LAYER_LUNARG_gfxreconstruct
    lib=$(plutil -extract layer.library_path raw -o - "$dir/$GFXR_MANIFEST" 2>/dev/null) || {
        echo "Error: share/vulkan/explicit_layer.d/$GFXR_MANIFEST is missing or has no layer.library_path"
        exit 1
    }
    if [ ! -f "$dir/$lib" ]; then
        echo "Error: $GFXR_MANIFEST names $lib, which does not resolve from share/vulkan/explicit_layer.d"
        exit 1
    fi
    xcrun clang -O2 -o "$TMP_DIR/vklayers" "$REPO_DIR/smoke/vklayers.c"
    run_limited 60 "$log" env -i PATH=/usr/bin:/bin VK_LAYER_PATH="$dir" VK_LOADER_DEBUG=error,warn \
        "$TMP_DIR/vklayers" "$EXT_DIR/libvulkan.1.dylib" "$layer"
    if [ "$RUN_STATUS" -ne 0 ]; then
        echo "Error: lib/external/libvulkan.1.dylib does not list $layer from"
        echo "share/vulkan/explicit_layer.d/$GFXR_MANIFEST (status $RUN_STATUS)"
        cat "$log"
        exit 1
    fi
    echo "  The Vulkan loader lists $layer from share/vulkan/explicit_layer.d."
}

# check_compat_hooks: exit unless ntdll exports the hooks compatdb.so hands
# the settings of its built-in force_nx, opengl and emulate_modeset rules to:
# set_compat_force_nx, set_compat_opengl and set_compat_emulate_modeset.
# Without them compatdb.so only logs that a hook is missing, and every 32-bit
# program without NX_COMPAT runs with no-execute off, every process gets
# Apple's OpenGL, and a display mode change switches the display unless the
# registry says otherwise. The same for set_compat_capture, without which
# vulkan_capture and metal_capture record nothing,
# set_compat_linger_at_exit, without which a game that its own launcher
# started from Finder or the Dock ends with the launcher, and
# set_compat_nvext, without which a game with nvext gets Wine's driver
# values for the display adapters back each time it rebuilds them.
check_compat_hooks() {
    local hook
    for hook in set_compat_force_nx set_compat_opengl set_compat_emulate_modeset set_compat_capture \
        set_compat_linger_at_exit set_compat_nvext; do
        if ! nm -gU "$unixdir/ntdll.so" 2>/dev/null | awk '{print $NF}' | grep -xF "_$hook" >/dev/null; then
            echo "Error: $UNIX_DIR/ntdll.so does not export $hook, the hook through which"
            echo "compatdb.so hands that setting over; the Wine source lacks it"
            exit 1
        fi
    done
    echo "  ntdll exports set_compat_force_nx, set_compat_opengl, set_compat_emulate_modeset,"
    echo "  set_compat_capture, set_compat_linger_at_exit and set_compat_nvext."
}

# check_egl: exit unless OpenGL through Zink hangs together in the bundle:
# win32u.so opens lib/external/libEGL.1.dylib, which exports what win32u
# loads first and links the gallium library next to it, and the gallium
# library opens the Vulkan loader next to it: Zink dlopens
# "@rpath/libvulkan.1.dylib", and the gallium library's one LC_RPATH,
# @loader_path, which Step 3 keeps as it names lib/external itself,
# resolves that there.
check_egl() {
    local sym rpaths
    if ! grep -aF "@loader_path/../../external/libEGL.1.dylib" "$unixdir/win32u.so" >/dev/null; then
        echo "Error: $UNIX_DIR/win32u.so does not open @loader_path/../../external/libEGL.1.dylib"
        echo "(SONAME_LIBEGL missing from config.h or not patched; run build-wine.sh --clean)"
        exit 1
    fi
    for sym in _eglGetProcAddress _eglCreateWindowSurface; do
        if ! nm -gU "$EXT_DIR/libEGL.1.dylib" 2>/dev/null | awk '{print $NF}' | grep -xF "$sym" >/dev/null; then
            echo "Error: lib/external/libEGL.1.dylib does not export $sym"
            exit 1
        fi
    done
    if ! otool -L "$EXT_DIR/libEGL.1.dylib" | awk '{print $1}' | grep -xF "@loader_path/$MESA_GALLIUM" >/dev/null; then
        echo "Error: lib/external/libEGL.1.dylib does not load @loader_path/$MESA_GALLIUM"
        exit 1
    fi
    rpaths=$(otool -l "$EXT_DIR/$MESA_GALLIUM" | awk '$1 == "cmd" { r = ($2 == "LC_RPATH") } r && $1 == "path" { print $2 }')
    if ! grep -aF "@rpath/libvulkan.1.dylib" "$EXT_DIR/$MESA_GALLIUM" >/dev/null \
        || [ "$rpaths" != "@loader_path" ]; then
        echo "Error: lib/external/$MESA_GALLIUM does not open @rpath/libvulkan.1.dylib with"
        echo "@loader_path as its only LC_RPATH (it has: ${rpaths:-none})"
        exit 1
    fi
    echo "  win32u.so opens lib/external/libEGL.1.dylib, which loads $MESA_GALLIUM, which opens the Vulkan loader."
}

# check_wine_sdk: exit unless the Wine SDK build-wine.sh staged is for the
# Wine source as it is now, which DXMT's DLLs were linked against and whose
# x86_64 link libraries and graphics tests a full bundle carries, and, for a
# full bundle, holds every test of WINE_TESTS and their VERSION (an SDK
# staged before the tests or VERSION were has a current WINE_COMMIT and lacks
# them).
check_wine_sdk() {
    local pe t
    if [ "$(cat "$WINE_SDK_DIR/WINE_COMMIT" 2>/dev/null)" != "$(wine_src_commit)" ]; then
        echo "Error: the Wine SDK at $WINE_SDK_DIR is for $(cat "$WINE_SDK_DIR/WINE_COMMIT" 2>/dev/null || echo nothing),"
        echo "but $WINE_SRC is at $(wine_src_commit) (run build-wine.sh)"
        exit 1
    fi
    if [ "$RUNTIME_ONLY" -eq 0 ]; then
        for pe in $WINE_TEST_PE_DIRS; do
            for t in $(wine_tests "$pe"); do
                if [ ! -f "$WINE_SDK_DIR/lib/wine/tests/$pe/${t}_test.exe" ]; then
                    echo "Error: the Wine SDK at $WINE_SDK_DIR has no lib/wine/tests/$pe/${t}_test.exe (run build-wine.sh)"
                    exit 1
                fi
            done
        done
        if [ ! -s "$WINE_SDK_DIR/lib/wine/tests/VERSION" ]; then
            echo "Error: the Wine SDK at $WINE_SDK_DIR has no lib/wine/tests/VERSION (run build-wine.sh)"
            exit 1
        fi
    fi
    echo "  Wine SDK: $(cat "$WINE_SDK_DIR/WINE_COMMIT")"
}

# The version of the Wine Mono release redist.env pins, from the file name in
# WINE_MONO_URL (wine-mono-<version>-arm64.tar.xz); the directory of the
# bundle Step 4c unpacks it to, which the release's tarball names; and the
# text of its licences, in this repository's licenses/.
WINE_MONO_VERSION=${WINE_MONO_URL##*/wine-mono-}
WINE_MONO_VERSION=${WINE_MONO_VERSION%-arm64.tar.xz}
WINE_MONO_DIR="share/wine/mono/wine-mono-$WINE_MONO_VERSION"
WINE_MONO_LICENSE=share/licenses/wine-mono.txt

# check_wine_mono_pin: exit unless redist.env pins the Wine Mono release, and
# the source tarball of the same release, whose version is WINE_MONO_VERSION
# in the Wine source's mscoree: mscoree looks for wine-mono-<that version>
# alone. licenses/wine-mono.txt has to name it too, since its texts come from
# that release's source.
check_wine_mono_pin() {
    local header="$WINE_SRC/dlls/mscoree/mscoree_private.h" want
    want=$(sed -n 's/^#define WINE_MONO_VERSION "\(.*\)"$/\1/p' "$header" 2>/dev/null)
    if [ -z "$want" ]; then
        echo "Error: $header defines no WINE_MONO_VERSION, the Wine Mono version mscoree looks for"
        exit 1
    fi
    if [ "${WINE_MONO_URL##*/}" != "wine-mono-$want-arm64.tar.xz" ] ||
       [ "${WINE_MONO_SRC_URL##*/}" != "wine-mono-$want-src.tar.xz" ]; then
        echo "Error: redist.env pins Wine Mono as $WINE_MONO_URL"
        echo "and $WINE_MONO_SRC_URL, but the Wine source's mscoree looks for $want"
        echo "(bump the WINE_MONO_* pins and licenses/wine-mono.txt)"
        exit 1
    fi
    if ! head -n 1 "$REPO_DIR/licenses/wine-mono.txt" 2>/dev/null |
            grep -qF "$WINE_MONO_DIR is Wine Mono $want "; then
        echo "Error: licenses/wine-mono.txt does not start with the line that names Wine Mono $want"
        echo "(take its texts from wine-mono-$want-src.tar.xz)"
        exit 1
    fi
    echo "  Wine Mono: $WINE_MONO_VERSION, the version mscoree looks for"
}

# check_dxmt_build: exit unless build-dxmt.sh staged all of DXMT from the
# commit DXMT_REF (dxmt-src.ref unless the environment sets it) names now.
# The DLLs and winemetal.so share a private call interface, so they must be
# one build: the COMMIT build-dxmt.sh wrote last, and the DESCRIBE it
# recorded, which d3d11.dll carries as its version string. Needs the
# network, to resolve a branch or tag.
check_dxmt_build() {
    local f describe built want from
    built=$(cat "$DXMT_DIST/COMMIT" 2>/dev/null) || {
        echo "Error: $DXMT_DIST has no COMMIT; build-dxmt.sh has not staged it (run build-wine.sh)"
        exit 1
    }
    want=$(src_ref_commit "$DXMT_REF" "$DXMT_REPO")
    from=$(ref_source DXMT_REF dxmt-src.ref)
    if [ -z "$want" ]; then
        echo "Error: cannot resolve $from ($DXMT_REF) in $DXMT_REPO"
        exit 1
    fi
    if [ "$built" != "$want" ]; then
        echo "Error: DXMT was built from $built, but $from now names $want"
        echo "(run build-dxmt.sh)"
        exit 1
    fi
    for f in "$PE64_DIR/dxgi.dll" "$PE64_DIR/d3d10core.dll" "$PE64_DIR/d3d11.dll" \
             "$PE64_DIR/winemetal.dll" "$PE64_DIR/nvngx.dll" "$PE64_DIR/nvapi64.dll" \
             i386-windows/dxgi.dll i386-windows/d3d10core.dll \
             i386-windows/d3d11.dll i386-windows/winemetal.dll "$UNIX_DIR/winemetal.so" DESCRIBE \
             d3d12_contract.hpp; do
        if [ ! -f "$DXMT_DIST/$f" ]; then
            echo "Error: no $f in $DXMT_DIST (run build-dxmt.sh)"
            exit 1
        fi
    done
    # Linked against this Wine source's winemac.so, ntdll.so and SDK.
    if [ "$(cat "$DXMT_DIST/WINE_COMMIT" 2>/dev/null)" != "$(wine_src_commit)" ]; then
        echo "Error: $DXMT_DIST was built against Wine $(cat "$DXMT_DIST/WINE_COMMIT" 2>/dev/null || echo unknown),"
        echo "but $WINE_SRC is at $(wine_src_commit) (run build-dxmt.sh)"
        exit 1
    fi
    describe=$(cat "$DXMT_DIST/DESCRIBE")
    for f in "$PE64_DIR/d3d11.dll" i386-windows/d3d11.dll; do
        if ! strings -a "$DXMT_DIST/$f" | grep -xF "$describe" >/dev/null; then
            echo "Error: $DXMT_DIST/$f is not DXMT $describe"
            exit 1
        fi
    done
    check_dist_licenses "$DXMT_DIST" build-dxmt.sh dxmt
    echo "  DXMT: $describe ($built)"
}

# check_vkd3d_proton_build: exit unless build-vkd3d-proton.sh staged both of
# vkd3d-proton's DLLs, ARM64X only, from the commit VKD3D_PROTON_REF
# (vkd3d-proton-src.ref unless the environment sets it) names now, the
# COMMIT it wrote last, with the patches pins/vkd3d-proton-patches has now.
# Its WINE_COMMIT is not compared: the DLLs link nothing of Wine, and the
# builtin mark winebuild gave them does not change with Wine. Needs the
# network, to resolve a branch or tag.
check_vkd3d_proton_build() {
    local f built want from
    built=$(cat "$VKD3D_PROTON_DIST/COMMIT" 2>/dev/null) || {
        echo "Error: $VKD3D_PROTON_DIST has no COMMIT; build-vkd3d-proton.sh has not staged it (run build-wine.sh)"
        exit 1
    }
    want=$(src_ref_commit "$VKD3D_PROTON_REF" "$VKD3D_PROTON_REPO")
    from=$(ref_source VKD3D_PROTON_REF vkd3d-proton-src.ref)
    if [ -z "$want" ]; then
        echo "Error: cannot resolve $from ($VKD3D_PROTON_REF) in $VKD3D_PROTON_REPO"
        exit 1
    fi
    if [ "$built" != "$want" ]; then
        echo "Error: vkd3d-proton was built from $built, but $from now names $want"
        echo "(run build-vkd3d-proton.sh)"
        exit 1
    fi
    for f in "$PE64_DIR/d3d12.dll" "$PE64_DIR/d3d12core.dll" DESCRIBE PATCHES PATCHED_COMMIT; do
        if [ ! -f "$VKD3D_PROTON_DIST/$f" ]; then
            echo "Error: no $f in $VKD3D_PROTON_DIST (run build-vkd3d-proton.sh)"
            exit 1
        fi
    done
    if [ "$(cat "$VKD3D_PROTON_DIST/PATCHES")" != "$(vkd3d_proton_patches)" ]; then
        echo "Error: vkd3d-proton was built with other patches than pins/vkd3d-proton-patches has now"
        echo "(run build-vkd3d-proton.sh)"
        exit 1
    fi
    check_dist_licenses "$VKD3D_PROTON_DIST" build-vkd3d-proton.sh vkd3d-proton
    echo "  vkd3d-proton: $(cat "$VKD3D_PROTON_DIST/DESCRIBE") ($built)"
}

# check_mullion_build: exit unless build-mullion.sh staged all of Mullion
# from the commit MULLION_REF (mullion-src.ref unless the environment sets
# it) names now, linked against this Wine, as check_dxmt_build does for
# DXMT, with the header of what its D3D12 and DXMT's DXGI ask of each other
# the same as DXMT's. Needs the network, to resolve a branch or tag.
check_mullion_build() {
    local f describe built want from
    built=$(cat "$MULLION_DIST/COMMIT" 2>/dev/null) || {
        echo "Error: $MULLION_DIST has no COMMIT; build-mullion.sh has not staged it (run build-wine.sh)"
        exit 1
    }
    want=$(src_ref_commit "$MULLION_REF" "$MULLION_REPO")
    from=$(ref_source MULLION_REF mullion-src.ref)
    if [ -z "$want" ]; then
        echo "Error: cannot resolve $from ($MULLION_REF) in $MULLION_REPO"
        exit 1
    fi
    if [ "$built" != "$want" ]; then
        echo "Error: Mullion was built from $built, but $from now names $want"
        echo "(run build-mullion.sh)"
        exit 1
    fi
    for f in $MULLION_FILES DESCRIBE d3d12_contract.hpp; do
        if [ ! -f "$MULLION_DIST/$f" ]; then
            echo "Error: no $f in $MULLION_DIST (run build-mullion.sh)"
            exit 1
        fi
    done
    if [ "$(cat "$MULLION_DIST/WINE_COMMIT" 2>/dev/null)" != "$(wine_src_commit)" ]; then
        echo "Error: $MULLION_DIST was built against Wine $(cat "$MULLION_DIST/WINE_COMMIT" 2>/dev/null || echo unknown),"
        echo "but $WINE_SRC is at $(wine_src_commit) (run build-mullion.sh)"
        exit 1
    fi
    describe=$(cat "$MULLION_DIST/DESCRIBE")
    if ! strings -a "$MULLION_DIST/$PE64_DIR/d3d12core.dll" | grep -xF "$describe" >/dev/null; then
        echo "Error: $MULLION_DIST/$PE64_DIR/d3d12core.dll is not Mullion $describe"
        exit 1
    fi
    if ! cmp "$DXMT_DIST/d3d12_contract.hpp" "$MULLION_DIST/d3d12_contract.hpp"; then
        echo "Error: DXMT and Mullion were built with different src/dxgi/d3d12_contract.hpp,"
        echo "so Mullion's D3D12 would not run on DXMT's DXGI"
        exit 1
    fi
    check_dist_licenses "$MULLION_DIST" build-mullion.sh mullion
    echo "  Mullion: $describe ($built)"
}

# The files of MULLION_DIST that go into the mullion tree, relative to it
# and to the tree alike.
MULLION_FILES="$PE64_DIR/d3d12.dll $PE64_DIR/d3d12core.dll $PE64_DIR/nvngx.dll
               $PE64_DIR/nvapi64.dll $PE64_DIR/mullionmetal.dll $UNIX_DIR/mullionmetal.so"

# The components besides Wine that these scripts build from source and the
# graphics tests run on, as <name>:<dist variable>/<file with its commit>.
# lib/wine/tests/COMPONENTS (Step 2d) names the commit of each, so test
# results can be told apart by what they ran on, also in a copy of
# lib/wine/tests taken alone. vkd3d-proton's is that of the patched tree, so
# that a changed patch shows too.
TEST_COMPONENTS="mesa:MESA_DIST/COMMIT vulkan-loader:MESA_DIST/LOADER_COMMIT
                 dxmt:DXMT_DIST/COMMIT vkd3d-proton:VKD3D_PROTON_DIST/PATCHED_COMMIT
                 mullion:MULLION_DIST/COMMIT fex:FEX_DIST/COMMIT"

# test_components: print lib/wine/tests/COMPONENTS, one <name>=<commit> line
# per TEST_COMPONENTS: the commit its build script wrote into its dist, whose
# source the preflight has compared with the pin, so nothing is resolved again.
test_components() {
    local c ref var file commit
    for c in $TEST_COMPONENTS; do
        ref=${c#*:}
        var=${ref%%/*}
        file="${!var}/${ref#*/}"
        commit=$(cat "$file" 2>/dev/null) || {
            echo "Error: no $file" >&2
            exit 1
        }
        echo "${c%%:*}=$commit"
    done
}

# check_test_components <file>: report every way <file> is not a COMPONENTS
# with exactly one <name>=<commit> line for each name of TEST_COMPONENTS and
# nothing else, the commit a full 40-hex one, and set MISSING=1.
check_test_components() {
    local c line name commit known="" seen=""
    for c in $TEST_COMPONENTS; do
        known="${known:+$known }${c%%:*}"
    done
    while IFS= read -r line || [ -n "$line" ]; do
        name=${line%%=*}
        commit=${line#*=}
        if ! [[ "$line" =~ ^[a-z0-9-]+= ]] || ! in_list "$name" "$known"; then
            echo "  ERROR: lib/wine/tests/COMPONENTS has the line '$line', not <name>=<commit> for one of: $known"
            MISSING=1
        elif in_list "$name" "$seen"; then
            echo "  ERROR: lib/wine/tests/COMPONENTS names $name twice"
            MISSING=1
        else
            seen="$seen $name"
            if ! [[ "$commit" =~ ^[0-9a-f]{40}$ ]]; then
                echo "  ERROR: lib/wine/tests/COMPONENTS gives $name the commit '$commit', not a full commit hash"
                MISSING=1
            fi
        fi
    done < "$1"
    for name in $known; do
        if ! in_list "$name" "$seen"; then
            echo "  ERROR: lib/wine/tests/COMPONENTS does not name $name"
            MISSING=1
        fi
    done
}

# ── Loader app ──────────────────────────────────────────────────────────
# The loader needs com.apple.developer.cross-architecture-support,
# with which the kernel leaves most of the loader's __PAGEZERO replaceable, so
# Wine can claim the low address space its i386 code needs (the same
# entitlement gates the hardware x86 memory ordering FEX runs x86 code with,
# see FEX_HARDWARE_TSO in the environment variables of README.md). That
# entitlement is restricted: it is only honoured with a provisioning profile
# that grants it, embedded in an app bundle, and a signature by a
# certificate of the same team. So the loader is wine.app, which Wine's make
# install builds in lib/wine/<unix> and Step 2b moves to the root of the
# bundle with the installed tree inside it, the Wine processes ntdll starts
# run from it, and the entry points outside it reach it through symlinks.
# Everything about the signature comes from the
# profile in LOADER_PROFILE: the entitlements, the bundle identifier and the
# team whose certificate signs.

# check_embedded_info_plist <loader> <Info.plist>: print an error and return
# 1 unless the Info.plist the loader binary embeds is <Info.plist>, compared
# as XML so that a binary or reformatted file passes. A process that runs the
# loader outside wine.app takes the embedded one, so a difference gives it
# another identity or Metal compiler cache than wine.app's processes.
check_embedded_info_plist() {
    local plist="$TMP_DIR/loader-embedded.plist"
    if [ ! -f "$1" ]; then
        echo "Error: no loader binary at $1 (run build-wine.sh)"
        return 1
    fi
    rm -f "$plist"
    if ! xcrun segedit "$1" -extract __TEXT __info_plist "$plist" >/dev/null 2>&1; then
        echo "Error: the loader at $1 embeds no Info.plist (build-wine.sh builds one that"
        echo "does from Wine's arm64-patched branch at wine-11.23 or later with the"
        echo "LOADER_INFO_PLIST configure variable)"
        return 1
    fi
    if ! diff <(plutil -convert xml1 -o - "$plist") <(plutil -convert xml1 -o - "$2") \
            > "$TMP_DIR/loader-plist.diff" 2>&1; then
        echo "Error: the Info.plist the loader at $1 embeds is not $2 (< embedded, > file):"
        cat "$TMP_DIR/loader-plist.diff"
        return 1
    fi
}

# check_build_loader: exit unless the build's loader embeds its wine.app's
# Info.plist and that names LOADER_BUNDLE_ID and the version of WINE_SRC, so
# a build made for another profile, with Wine's own Info.plist or before the
# source moved stops here, before anything is deleted.
check_build_loader() {
    local app="$BUILD_DIR/loader/wine.app" id want got
    check_embedded_info_plist "$app/Contents/MacOS/wine" "$app/Contents/Info.plist" || exit 1
    id=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$app/Contents/Info.plist" 2>/dev/null)
    if [ "$id" != "$LOADER_BUNDLE_ID" ]; then
        echo "Error: the loader in $BUILD_DIR has the bundle identifier '$id', not"
        echo "$LOADER_BUNDLE_ID, which the provisioning profile grants (run build-wine.sh)"
        exit 1
    fi
    # Step 1's make install writes the current version into version.c, but
    # only build-wine.sh writes the Info.plist.
    want=$(loader_short_version "$(wine_src_version)")
    got=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$app/Contents/Info.plist" 2>/dev/null)
    if [ "$got" != "$want" ]; then
        echo "Error: the loader in $BUILD_DIR has the version '$got' in its Info.plist, but"
        echo "$WINE_SRC is at $want (run build-wine.sh)"
        exit 1
    fi
}

# loader_preflight: read LOADER_PROFILE and find the signing identity, or
# exit. Sets LOADER_PLIST (the decoded profile), LOADER_TEAM,
# LOADER_BUNDLE_ID, LOADER_IDENTITY (the certificate's SHA-1) and
# LOADER_IDENTITY_NAME. Runs before anything is deleted, so a bad profile
# costs nothing.
loader_preflight() {
    local expires now certs cert i id
    if [ ! -f "$LOADER_PROFILE" ]; then
        echo "Error: no provisioning profile at $LOADER_PROFILE"
        exit 1
    fi
    LOADER_PLIST="$TMP_DIR/loader-profile.plist"
    security cms -D -i "$LOADER_PROFILE" > "$LOADER_PLIST" 2>/dev/null || {
        echo "Error: $LOADER_PROFILE is not a signed provisioning profile"
        exit 1
    }
    # Both are ISO 8601 in UTC, so they compare as strings.
    expires=$(plutil -extract ExpirationDate raw -o - "$LOADER_PLIST" 2>/dev/null) || {
        echo "Error: the provisioning profile has no ExpirationDate"
        exit 1
    }
    now=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    if [[ "$expires" < "$now" ]]; then
        echo "Error: the provisioning profile expired on $expires"
        exit 1
    fi
    if [ "$(/usr/libexec/PlistBuddy -c 'Print :Entitlements:com.apple.developer.cross-architecture-support' \
            "$LOADER_PLIST" 2>/dev/null)" != true ]; then
        echo "Error: the provisioning profile does not grant"
        echo "com.apple.developer.cross-architecture-support"
        exit 1
    fi
    LOADER_BUNDLE_ID=$(loader_bundle_id "$LOADER_PROFILE" 2>&1) || {
        echo "$LOADER_BUNDLE_ID"
        exit 1
    }
    LOADER_TEAM=$(/usr/libexec/PlistBuddy -c 'Print :TeamIdentifier:0' "$LOADER_PLIST")
    check_build_loader
    # The identity is picked by SHA-1 rather than by name, since several
    # certificates can share a name: the first valid one of the profile's
    # team that is also one of the certificates the profile lists, since
    # macOS rejects the profile for a signature by any other.
    certs=""
    i=0
    while cert=$(plutil -extract "DeveloperCertificates.$i" raw -o - "$LOADER_PLIST" 2>/dev/null); do
        certs="$certs $(printf '%s' "$cert" | base64 --decode | shasum -a 1 | cut -d' ' -f1 | tr a-f A-F)"
        i=$((i + 1))
    done
    LOADER_IDENTITY=""
    for id in $(security find-identity -v -p codesigning \
                | awk -v team="($LOADER_TEAM)\"" 'index($0, team) { print $2 }'); do
        if in_list "$id" "$certs"; then
            LOADER_IDENTITY=$id
            break
        fi
    done
    if [ -z "$LOADER_IDENTITY" ]; then
        echo "Error: no valid code signing identity of team $LOADER_TEAM in the keychain"
        echo "is among the certificates the provisioning profile lists"
        exit 1
    fi
    LOADER_IDENTITY_NAME=$(security find-identity -v -p codesigning \
        | awk -v id="$LOADER_IDENTITY" '$2 == id { sub(/^[^"]*"/, ""); sub(/"$/, ""); print; exit }')
    echo "  Loader: $LOADER_BUNDLE_ID, signed by $LOADER_IDENTITY_NAME (profile expires $expires)."
}

# The entitlements the loader claims on top of the profile's, for the hardened
# runtime, which notarization and Mach9's install verification require. Each
# lifts a restriction of the runtime that Wine runs into:
#   cs.allow-jit                      FEX's code buffers are MAP_JIT memory
#                                     (MEM_EXTENDED_PARAMETER_WINE_UNIX_JIT)
#   cs.disable-executable-page-protection
#                                     ntdll gives anonymous memory an
#                                     executable protection (VirtualAlloc and
#                                     VirtualProtect with PAGE_EXECUTE_*), and
#                                     Windows code expects a
#                                     PAGE_EXECUTE_READWRITE page to be
#                                     writable and executable at once. It
#                                     covers what
#                                     cs.allow-unsigned-executable-memory
#                                     would allow, so that one is not claimed
#   cs.disable-library-validation     package_loader signs the bundle's own
#                                     Mach-O files by the loader's team, but a
#                                     module installed into the tree after the
#                                     bundle step, such as a development build
#                                     of mtld3d, is signed ad hoc
#   device.audio-input                winecoreaudio's capture devices (voice
#                                     chat); the runtime denies the microphone
#                                     without it. Info.plist carries the
#                                     NSMicrophoneUsageDescription macOS
#                                     requires once the loader is the process
#                                     the microphone prompt is for; without it
#                                     macOS kills the process on access
# On macOS 27 a process with the cross-architecture entitlement runs Wine and
# FEX with only library validation disabled, but the first two are what
# Apple documents for what Wine does, and they keep it running if that
# relaxation goes. Not claimed: device.camera (this Wine has no video capture
# on macOS) and cs.allow-dyld-environment-variables (nothing in the bundle
# uses DYLD_* variables; the libraries are found through @loader_path).
LOADER_RUNTIME_ENTITLEMENTS="com.apple.security.cs.allow-jit
com.apple.security.cs.disable-executable-page-protection
com.apple.security.cs.disable-library-validation
com.apple.security.device.audio-input"

# macho_scan: read NUL-separated paths on stdin and print, NUL-separated,
# those that are Mach-O files, thin or universal, by their magic, as
# is_macho in launcher/scripts/codesign-bundle.sh judges them: Java class
# files share the universal magic, and have their version, 45 or more, where
# a universal file has its small slice count. One perl process reads every
# file, as in pe_scan.
macho_scan() {
    perl -0 -ne '
        chomp;
        my $f = $_;
        open(my $h, "<", $f) or die "Error: cannot open $f: $!\n";
        binmode $h;
        my $n = read($h, my $head, 8);
        close $h;
        next unless defined $n && $n >= 4;
        my $magic = unpack("N", substr($head, 0, 4));
        my $thin = grep { $_ == $magic } (0xfeedface, 0xfeedfacf, 0xcefaedfe, 0xcffaedfe);
        my $fat = ($magic == 0xcafebabe || $magic == 0xcafebabf)
            && $n == 8 && unpack("N", substr($head, 4, 4)) < 30;
        print "$f\0" if $thin || $fat;
    '
}

# apple_signed <file>: succeed when <file> carries Apple's own signature,
# which is left as it is, as codesign-bundle.sh does: re-signing it would
# only replace Apple's authority, and the notary service takes it as it is.
apple_signed() {
    case "$(codesign -d -vv "$1" 2>&1)" in
        *"Authority=Software Signing"*"Authority=Apple Code Signing Certification Authority"*) return 0 ;;
    esac
    return 1
}

# sign_machos <file>...: sign each Mach-O file, a path under SIGN_ROOT, with
# LOADER_IDENTITY, the hardened runtime, the timestamp flag in
# SIGN_TIMESTAMP and no entitlements, replacing its signature, unless Apple
# signed it. Runs in parallel batches under xargs, so it reports instead of
# exiting: an error goes to $SIGN_ERRORS/<n>. Prints "signed <file>" or
# "apple <file>" for each, relative to SIGN_ROOT.
sign_machos() {
    local f rel out
    for f in "$@"; do
        rel="${f#"$SIGN_ROOT"/}"
        if apple_signed "$f"; then
            echo "apple $rel"
            continue
        fi
        out="$SIGN_ERRORS/$(printf '%s' "$rel" | tr '/' '%')"
        if ! codesign --force --options runtime "$SIGN_TIMESTAMP" --sign "$LOADER_IDENTITY" \
                "$f" 2>"$out.log"; then
            { echo "Error: signing $rel failed:"; cat "$out.log"; } > "$out"
            rm -f "$out.log"
            continue
        fi
        rm -f "$out.log"
        echo "signed $rel"
    done
}

# check_machos <file>...: print "FAIL(<reason>) <file>" for each Mach-O file
# that does not carry a valid signature by LOADER_IDENTITY_NAME of team
# LOADER_TEAM with the hardened runtime, a secure timestamp unless
# LOADER_TIMESTAMP=0, and no get-task-allow, which the notary service
# rejects; a file Apple signed only has to verify. Prints "OK <file>" for
# each file that passes, so the caller can tell a batch that died from one
# that found nothing wrong. Runs in parallel batches under xargs, as
# sign_machos.
check_machos() {
    local f info ok
    for f in "$@"; do
        if ! codesign --verify --strict "$f" 2>/dev/null; then
            echo "FAIL(signature) $f"
            continue
        fi
        info=$(codesign -dvv "$f" 2>&1)
        case "$info" in
            *"Authority=Software Signing"*"Authority=Apple Code Signing Certification Authority"*)
                echo "OK $f"
                continue
                ;;
        esac
        ok=1
        if ! grep -qxF "Authority=$LOADER_IDENTITY_NAME" <<< "$info" \
            || ! grep -qxF "TeamIdentifier=$LOADER_TEAM" <<< "$info"; then
            echo "FAIL(not $LOADER_IDENTITY_NAME) $f"
            ok=0
        fi
        if ! grep -q '^CodeDirectory.*flags=.*runtime' <<< "$info"; then
            echo "FAIL(no hardened runtime) $f"
            ok=0
        fi
        if [ "$LOADER_TIMESTAMP" = 1 ] && ! grep -q '^Timestamp=' <<< "$info"; then
            echo "FAIL(no secure timestamp) $f"
            ok=0
        fi
        if codesign -d --entitlements - --xml "$f" 2>/dev/null | grep -q get-task-allow; then
            echo "FAIL(get-task-allow) $f"
            ok=0
        fi
        if [ "$ok" -eq 1 ]; then
            echo "OK $f"
        fi
    done
}

# seal_loader_app <app>: sign the loader app <app> as a whole with the
# entitlements package_loader wrote, the hardened runtime and the timestamp
# setting, without --deep: codesign signs its main executable,
# Contents/MacOS/wine, with the entitlements and seals everything else in
# it, the code in Contents/Frameworks and Contents/SharedSupport as it is
# signed already, so no entitlement reaches another Mach-O.
seal_loader_app() {
    if ! codesign --force --options runtime "$(loader_timestamp_flag)" --sign "$LOADER_IDENTITY" \
            --entitlements "$LOADER_ENTITLEMENTS" "$1"; then
        if [ "$LOADER_TIMESTAMP" = 1 ]; then
            echo "Error: signing $1 failed; a secure timestamp needs Apple's timestamp"
            echo "server, so offline set LOADER_TIMESTAMP=0 (the result cannot be notarized)"
        else
            echo "Error: signing $1 failed"
        fi
        exit 1
    fi
}

# The entitlements file package_loader writes and seal_loader_app signs
# with.
LOADER_ENTITLEMENTS="$TMP_DIR/loader-entitlements.plist"

# package_loader: make the wine.app Step 2b put at the root of the bundle,
# with the installed tree inside it, Mach9's loader app and sign it:
#   wine.app/Contents/{MacOS/wine, Info.plist, PkgInfo, embedded.provisionprofile}
#   wine.app/Contents/Frameworks/winerealloc.dylib
#   wine.app/Contents/SharedSupport/wine/   the installed tree (APP_TREE)
# make install leaves Mach9's Info.plist (write_loader_info_plist in
# lib/loader.sh), which the loader also embeds, a PkgInfo and the loader,
# which the build signed ad hoc (build-wine.sh configures no identity and no
# profile), as it signed Wine's other Mach-O files, and Step 3 the libraries
# it copies. The profile is copied in. Then, inside out: every Mach-O file
# of the tree, in parallel batches (sign_machos), the dylibs in
# Contents/Frameworks, which the loader links (winerealloc.dylib, the realloc
# interposer for 4K pages), and the app as a whole with the entitlements
# (seal_loader_app). Each signature is by LOADER_IDENTITY with the hardened
# runtime and, unless LOADER_TIMESTAMP=0, a secure timestamp from Apple's
# server, and replaces the ad hoc one; only code Apple signed keeps its
# signature. The app's signature seals the tree, so this is the last step
# that writes into it.
package_loader() {
    local app="$APP_DIR" key dylib e signed apple
    if [ ! -f "$app/Contents/MacOS/wine" ] || [ -L "$app/Contents/MacOS/wine" ]; then
        echo "Error: no loader binary at wine.app/Contents/MacOS/wine (make install"
        echo "builds it from Wine's arm64-patched branch at wine-11.23 or later)"
        exit 1
    fi
    if [ ! -f "$app/Contents/Frameworks/winerealloc.dylib" ]; then
        echo "Error: no wine.app/Contents/Frameworks/winerealloc.dylib (make install"
        echo "builds it from Wine's arm64-patched branch with the realloc interposer)"
        exit 1
    fi
    cp "$LOADER_PROFILE" "$app/Contents/embedded.provisionprofile"

    # Only what the loader needs: its identity and the cross-architecture
    # entitlement, all three granted by the profile,
    # custom-x18-abi-toggle, which the loader claims for the custom x18 ABI
    # ntdll turns on while Windows code runs, which keeps its TEB pointer in
    # x18 (whether the mode works without the entitlement is untested), and
    # LOADER_RUNTIME_ENTITLEMENTS. Nothing else the profile allows (keychain
    # access groups) is claimed.
    rm -f "$LOADER_ENTITLEMENTS"
    /usr/libexec/PlistBuddy \
        -c "Add :com.apple.application-identifier string $LOADER_TEAM.$LOADER_BUNDLE_ID" \
        -c "Add :com.apple.developer.team-identifier string $LOADER_TEAM" \
        -c 'Add :com.apple.developer.cross-architecture-support bool true' \
        -c 'Add :com.apple.security.custom-x18-abi-toggle bool true' \
        "$LOADER_ENTITLEMENTS" >/dev/null
    for key in $LOADER_RUNTIME_ENTITLEMENTS; do
        /usr/libexec/PlistBuddy -c "Add :$key bool true" "$LOADER_ENTITLEMENTS" >/dev/null
    done

    # pipefail in a subshell, so a failing find or perl stops the step
    # instead of handing xargs an empty list.
    (
        set -o pipefail
        find "$TREE_DIR" -type f -print0 | macho_scan > "$TMP_DIR/tree-machos"
    )
    if [ ! -s "$TMP_DIR/tree-machos" ]; then
        echo "Error: no Mach-O file in wine.app/$APP_TREE"
        exit 1
    fi
    SIGN_ROOT="$TREE_DIR"
    SIGN_ERRORS="$TMP_DIR/sign-errors"
    SIGN_TIMESTAMP=$(loader_timestamp_flag)
    mkdir -p "$SIGN_ERRORS"
    export LOADER_IDENTITY SIGN_ROOT SIGN_TIMESTAMP SIGN_ERRORS
    export -f sign_machos apple_signed
    xargs -0 -n 16 -P "$(sysctl -n hw.ncpu)" /bin/bash -c 'sign_machos "$@"' _ \
        < "$TMP_DIR/tree-machos" > "$TMP_DIR/tree-signed"
    if [ -n "$(ls "$SIGN_ERRORS")" ]; then
        for e in $(ls "$SIGN_ERRORS" | LC_ALL=C sort); do
            cat "$SIGN_ERRORS/$e"
        done
        if [ "$LOADER_TIMESTAMP" = 1 ]; then
            echo "Error: signing the tree failed; a secure timestamp needs Apple's timestamp"
            echo "server, so offline set LOADER_TIMESTAMP=0 (the result cannot be notarized)"
        else
            echo "Error: signing the tree failed"
        fi
        exit 1
    fi
    signed=$(grep -c '^signed ' "$TMP_DIR/tree-signed" || true)
    apple=$(grep -c '^apple ' "$TMP_DIR/tree-signed" || true)
    echo "    wine.app/$APP_TREE: $signed Mach-O files signed, $apple left as Apple signed them"
    for dylib in "$app"/Contents/Frameworks/*.dylib; do
        echo "    wine.app/Contents/Frameworks/${dylib##*/}"
        if ! codesign --force --options runtime "$(loader_timestamp_flag)" --sign "$LOADER_IDENTITY" \
                "$dylib"; then
            echo "Error: signing ${dylib##*/} failed"
            exit 1
        fi
    done
    echo "    wine.app ($LOADER_BUNDLE_ID)"
    seal_loader_app "$app"
}

# loader_timestamp_flag: the codesign option for LOADER_TIMESTAMP.
loader_timestamp_flag() {
    if [ "$LOADER_TIMESTAMP" = 1 ]; then echo --timestamp; else echo --timestamp=none; fi
}

# check_loader_app [<bundle>]: fail unless wine.app carries a valid signature
# by the profile's team with the entitlements package_loader gave it, every
# Mach-O file in it is signed for notarization, and the root of the bundle is
# laid out as Step 2b made it (check_bundle_root in profile.sh), in
# <bundle>, or WINE_DIR without one.
check_loader_app() {
    local bundle="${1:-$WINE_DIR}"
    local app="$bundle/wine.app" info signed="$TMP_DIR/signed-entitlements.plist" key want got pair
    local version pagezero count checked
    check_bundle_root "$bundle"
    if ! codesign --verify --deep --strict "$app" 2>"$TMP_DIR/codesign.log"; then
        echo "Error: wine.app does not verify:"
        cat "$TMP_DIR/codesign.log"
        exit 1
    fi
    check_embedded_info_plist "$app/Contents/MacOS/wine" "$app/Contents/Info.plist" || exit 1
    # The interposers act only from a library the loader links.
    if ! otool -L "$app/Contents/MacOS/wine" \
            | grep -q '^[[:space:]]*@executable_path/../Frameworks/winerealloc.dylib '; then
        echo "Error: the loader does not link @executable_path/../Frameworks/winerealloc.dylib"
        exit 1
    fi
    echo "  wine.app's loader links winerealloc.dylib."
    # Every Mach-O file of the app, the loader, the dylibs in
    # Contents/Frameworks and the tree's, as notarization and the launcher's
    # verify_batch (codesign-bundle.sh) want each one: the app claims
    # disable-library-validation, so dyld would load them with any
    # signature, and an app that embeds the bundle leaves wine.app as it is.
    # The --deep --strict verify above checks only that they are intact.
    (
        set -o pipefail
        find "$app" -type f -print0 | macho_scan > "$TMP_DIR/app-machos"
    )
    export LOADER_IDENTITY_NAME LOADER_TEAM LOADER_TIMESTAMP
    export -f check_machos
    # pipefail in a subshell, so a batch that died fails the step; the
    # count of OK lines below catches one that died without a status.
    (
        set -o pipefail
        xargs -0 -n 16 -P "$(sysctl -n hw.ncpu)" /bin/bash -c 'check_machos "$@"' _ \
            < "$TMP_DIR/app-machos" | LC_ALL=C sort > "$TMP_DIR/app-machos-check"
    ) || {
        echo "Error: the signature check of wine.app's Mach-O files did not complete"
        exit 1
    }
    if grep -qv '^OK ' "$TMP_DIR/app-machos-check"; then
        grep -v '^OK ' "$TMP_DIR/app-machos-check" | sed "s|$app/|    wine.app/|"
        echo "Error: Mach-O files in wine.app are not signed for notarization"
        exit 1
    fi
    count=$(tr -cd '\0' < "$TMP_DIR/app-machos" | wc -c | tr -d ' ')
    checked=$(grep -c '^OK ' "$TMP_DIR/app-machos-check" || true)
    if [ "$count" -eq 0 ] || [ "$checked" -ne "$count" ]; then
        echo "Error: the signature check of wine.app's Mach-O files passed $checked of $count"
        exit 1
    fi
    echo "  wine.app's $count Mach-O files are signed by $LOADER_IDENTITY_NAME with the"
    echo "  hardened runtime and the loader's timestamp setting, or by Apple."
    info=$(codesign -dvv "$app" 2>&1)
    if ! grep -qxF "Authority=$LOADER_IDENTITY_NAME" <<< "$info" \
        || ! grep -qxF "TeamIdentifier=$LOADER_TEAM" <<< "$info"; then
        echo "Error: wine.app is not signed by $LOADER_IDENTITY_NAME:"
        echo "$info"
        exit 1
    fi
    if ! grep -q '^CodeDirectory.*flags=.*runtime' <<< "$info"; then
        echo "Error: wine.app is not signed with the hardened runtime"
        exit 1
    fi
    if [ "$LOADER_TIMESTAMP" = 1 ] && ! grep -q '^Timestamp=' <<< "$info"; then
        echo "Error: wine.app's signature has no secure timestamp"
        exit 1
    fi
    codesign -d --entitlements - --xml "$app" > "$signed" 2>/dev/null
    # Exactly the set package_loader wrote: nothing missing, nothing extra.
    want=$(printf '%s\n' com.apple.application-identifier com.apple.developer.team-identifier \
               com.apple.developer.cross-architecture-support com.apple.security.custom-x18-abi-toggle \
               $LOADER_RUNTIME_ENTITLEMENTS | sort)
    got=$(/usr/libexec/PlistBuddy -c Print "$signed" 2>/dev/null \
              | sed -n 's/^    \([^ ]*\) = .*/\1/p' | sort)
    if [ "$got" != "$want" ]; then
        echo "Error: wine.app's entitlements are not the expected set:"
        diff <(echo "$want") <(echo "$got") | sed 's/^/    /'
        exit 1
    fi
    for key in com.apple.developer.cross-architecture-support com.apple.security.custom-x18-abi-toggle \
               $LOADER_RUNTIME_ENTITLEMENTS; do
        if [ "$(/usr/libexec/PlistBuddy -c "Print :$key" "$signed" 2>/dev/null)" != true ]; then
            echo "Error: wine.app's signature does not set $key to true"
            exit 1
        fi
    done
    if [ "$(/usr/libexec/PlistBuddy -c 'Print :com.apple.application-identifier' "$signed" 2>/dev/null)" \
            != "$LOADER_TEAM.$LOADER_BUNDLE_ID" ]; then
        echo "Error: wine.app's application identifier is not $LOADER_TEAM.$LOADER_BUNDLE_ID"
        exit 1
    fi
    if [ "$(/usr/libexec/PlistBuddy -c 'Print :com.apple.developer.team-identifier' "$signed" 2>/dev/null)" \
            != "$LOADER_TEAM" ]; then
        echo "Error: wine.app's team identifier is not $LOADER_TEAM"
        exit 1
    fi
    # The floor rests on these two: the loader's __PAGEZERO, which a macOS
    # below PAGEZERO_FLOOR maps the dyld shared cache into when it is above
    # 4 GB (profile.sh), and LSMinimumSystemVersion, which makes an older
    # macOS refuse the app instead of starting a loader that cannot run.
    pagezero=$(otool -l "$app/Contents/MacOS/wine" \
                   | awk '/segname __PAGEZERO/ { seg = 1 } seg && $1 == "vmsize" { print $2; exit }')
    if [[ ! "$pagezero" =~ ^0x[0-9a-f]+$ ]]; then
        echo "Error: the loader has no __PAGEZERO that otool reads"
        exit 1
    fi
    if (( pagezero > 0x100000000 )) && macos_newer "$PAGEZERO_FLOOR" "$MACOS_FLOOR"; then
        echo "Error: the loader's __PAGEZERO of $pagezero is above 4 GB, which needs macOS"
        echo "$PAGEZERO_FLOOR, but the floor is $MACOS_FLOOR: an older macOS maps the dyld"
        echo "shared cache inside it, and the loader does not start"
        exit 1
    fi
    if [ "$pagezero" != "$LOADER_PAGEZERO" ]; then
        echo "Error: the loader's __PAGEZERO is $pagezero, not $LOADER_PAGEZERO, the low"
        echo "reserved area Wine and FEX are laid out for"
        exit 1
    fi
    got=$(/usr/libexec/PlistBuddy -c 'Print :LSMinimumSystemVersion' "$app/Contents/Info.plist" 2>/dev/null)
    if [ "$got" != "$MACOS_FLOOR" ]; then
        echo "Error: wine.app's LSMinimumSystemVersion is '$got', not the floor $MACOS_FLOOR"
        exit 1
    fi
    echo "  wine.app's loader has the __PAGEZERO $pagezero and needs macOS $MACOS_FLOOR."
    # The identifier and the Mach9 keys write_loader_info_plist writes; the
    # signature binds Info.plist, which the strict verification above checks.
    for pair in "CFBundleIdentifier=$LOADER_BUNDLE_ID" CFBundleName=Mach9 CFBundleDisplayName=Mach9 \
                LSApplicationCategoryType=public.app-category.games \
                LSSupportsGameMode=true GCSupportsGameMode=true; do
        if [ "$(/usr/libexec/PlistBuddy -c "Print :${pair%%=*}" "$app/Contents/Info.plist" 2>/dev/null)" \
                != "${pair#*=}" ]; then
            echo "Error: wine.app's Info.plist does not set ${pair%%=*} to ${pair#*=}"
            exit 1
        fi
    done
    echo "  wine.app is $LOADER_BUNDLE_ID, named Mach9 and supports Game Mode."
    # The version keys write_loader_info_plist took from the Wine source,
    # against what the signed loader prints.
    if ! version=$("$bundle/bin/wine" --version) || [ -z "$version" ]; then
        echo "Error: $bundle/bin/wine --version failed"
        exit 1
    fi
    for pair in "CFBundleShortVersionString=$(loader_short_version "$version")" \
                "CFBundleVersion=$(loader_bundle_version "$version")"; do
        if [ "$(/usr/libexec/PlistBuddy -c "Print :${pair%%=*}" "$app/Contents/Info.plist" 2>/dev/null)" \
                != "${pair#*=}" ]; then
            echo "Error: wine.app's Info.plist does not set ${pair%%=*} to ${pair#*=}, which the"
            echo "loader's version $version gives"
            exit 1
        fi
    done
    echo "  wine.app's version is $(loader_short_version "$version") ($(loader_bundle_version "$version"))."
    if [ "$LOADER_TIMESTAMP" = 1 ]; then
        echo "  wine.app is signed by $LOADER_IDENTITY_NAME with the hardened runtime, a secure timestamp"
    else
        echo "  wine.app is signed by $LOADER_IDENTITY_NAME with the hardened runtime, no secure timestamp"
        echo "  (LOADER_TIMESTAMP=0: it cannot be notarized)"
    fi
    echo "  and the cross-architecture entitlement."
}

# check_bundle <dir>: exit unless <dir> is missing, empty but for a
# .DS_Store, or a directory that looks like a bundle, one with a bin/wine,
# which Step 0 may delete.
check_bundle() {
    if { [ -e "$1" ] || [ -L "$1" ]; } && [ ! -d "$1" ]; then
        echo "Error: $1 exists and is not a directory; not deleting what is not a bundle"
        exit 1
    fi
    if [ -d "$1" ] && [ ! -e "$1/bin/wine" ] && [ ! -L "$1/bin/wine" ] && has_entries "$1"; then
        echo "Error: $1 is not empty and has no bin/wine; not deleting what is not a bundle"
        exit 1
    fi
}

# A Finder window showing a directory of the bundle writes a .DS_Store into
# it at any time, also while this script runs. Such a file is not part of the
# bundle: tree_entries leaves it out, so the lists Step 6 compares do not
# depend on when one appeared, and remove_ds_store deletes them from the
# bundle and from the runtime-only copy, which must not ship one.

# tree_entries <dir>: print the path of everything under <dir> but regular
# files named .DS_Store, relative to it, sorted bytewise.
tree_entries() {
    (
        set -o pipefail
        cd "$1"
        find . -mindepth 1 ! \( -name .DS_Store -type f \) | sed 's|^\./||' | LC_ALL=C sort
    )
}

# remove_ds_store <dir>: delete every regular file named .DS_Store under
# <dir>; a directory or symlink of that name stays.
remove_ds_store() {
    find "$1" -name .DS_Store -type f -exec rm -f {} +
}

# remove_empty_dir <dir>: rmdir <dir>, which holds nothing but .DS_Store
# files, deleting those first. One can appear between the two, so a failed
# rmdir is tried again; a third failure is real and exits.
remove_empty_dir() {
    local _
    for _ in 1 2; do
        remove_ds_store "$1"
        if rmdir "$1" 2>/dev/null; then
            return 0
        fi
        sleep 1
    done
    remove_ds_store "$1"
    rmdir "$1"
}

# copy_runtime: copy the finished bundle to RUNTIME_WINE_DIR and remove from
# the copy what DEV_ONLY lists, then seal the copy's wine.app again and check
# the copy. ditto keeps the symlinks, modes and extended attributes, and
# clones the files on APFS. Only the topmost of the listed paths are
# removed, which takes everything under them along, and so are the
# .DS_Store files ditto copied. The development files lie in the tree inside
# wine.app, so removing them breaks the seal Step 4g made; every Mach-O file
# left is signed already, so only the app is signed again (seal_loader_app).
# The copy's wine.app then has a CDHash of its own: it is the one an app
# that embeds the copy carries, and the one the release staples a ticket to.
copy_runtime() {
    local runtime_cd dangling f p dev_paths=()
    ditto --clone "$WINE_DIR" "$RUNTIME_WINE_DIR"
    awk '{
        n = split($0, p, "/"); a = ""
        for (i = 1; i < n; i++) { a = a (i > 1 ? "/" : "") p[i]; if (a in top) next }
        top[$0] = 1; print
    }' "$DEV_ONLY" > "$TMP_DIR/dev-only-top.list"
    while IFS= read -r p; do
        dev_paths+=("$RUNTIME_WINE_DIR/$p")
    done < "$TMP_DIR/dev-only-top.list"
    remove_tree "${dev_paths[@]}"
    remove_ds_store "$RUNTIME_WINE_DIR"
    echo "  ${#dev_paths[@]} development paths removed from the copy."
    # What is left has to be the bundle without those paths, nothing more
    # or less.
    tree_entries "$WINE_DIR" > "$TMP_DIR/full-final.list"
    tree_entries "$RUNTIME_WINE_DIR" > "$TMP_DIR/runtime-final.list"
    if ! LC_ALL=C comm -23 "$TMP_DIR/full-final.list" "$DEV_ONLY" \
            | cmp -s - "$TMP_DIR/runtime-final.list"; then
        echo "Error: $RUNTIME_WINE_DIR is not the bundle without its development files:"
        LC_ALL=C comm -23 "$TMP_DIR/full-final.list" "$DEV_ONLY" \
            | diff - "$TMP_DIR/runtime-final.list" | head -20 | sed 's/^/    /'
        exit 1
    fi
    dangling=$(find "$RUNTIME_WINE_DIR" -type l ! -exec test -e {} \; -print)
    if [ -n "$dangling" ]; then
        echo "  ERROR: dangling symlinks in the copy:"
        while IFS= read -r f; do
            echo "    ${f#"$RUNTIME_WINE_DIR"/}"
        done <<< "$dangling"
        exit 1
    fi
    echo "  Sealing the copy's wine.app"
    seal_loader_app "$RUNTIME_WINE_DIR/wine.app"
    # The loader checks of Step 5, on the copy: its wine.app verifies, with
    # every Mach-O file in it, and its root holds the links into what is
    # left of the tree.
    check_loader_app "$RUNTIME_WINE_DIR"
    runtime_cd=$(codesign -dvvv "$RUNTIME_WINE_DIR/wine.app" 2>&1 | sed -n 's/^CDHash=//p')
    echo "  The copy's wine.app verifies, with the CDHash $runtime_cd."
}

# The bundle's dylibs.
EXT_DIR="$WINE_DIR/lib/external"

# Khronos' validation layers, which check_gl_host runs smoke/glstats.c under;
# the default of build-vulkan-validation-layers.sh. Not part of the bundle.
path_setting VULKAN_VALIDATION_LAYERS_DIST "$BUILD_TOP/vulkan-validation-layers/dist"
VVL_LAYER_DIR="$VULKAN_VALIDATION_LAYERS_DIST/share/vulkan/explicit_layer.d"

# check_validation_layers_build: on a Mac with a Metal 4 GPU, where the smoke
# test runs smoke/glstats.c under the validation layers (check_gl_host),
# exit unless build-vulkan-validation-layers.sh staged them completely from
# the commit redist.env pins. Without such a GPU the smoke test runs no Zink
# check (metal4_probe), so it needs none.
check_validation_layers_build() {
    metal4_probe
    [ "$METAL4" -eq 1 ] || return 0
    if [ "$(cat "$VULKAN_VALIDATION_LAYERS_DIST/COMMIT" 2>/dev/null)" != "$VULKAN_VALIDATION_LAYERS_GIT_COMMIT" ] ||
       [ ! -f "$VULKAN_VALIDATION_LAYERS_DIST/lib/libVkLayer_khronos_validation.dylib" ] ||
       [ ! -f "$VVL_LAYER_DIR/VkLayer_khronos_validation.json" ]; then
        echo "Error: $VULKAN_VALIDATION_LAYERS_DIST has no validation layers from"
        echo "$VULKAN_VALIDATION_LAYERS_GIT_COMMIT, which the smoke test runs a Zink check under"
        echo "on a Mac with a Metal 4 GPU (run bin/build-vulkan-validation-layers.sh)"
        exit 1
    fi
    echo "  Vulkan validation layers: $VULKAN_VALIDATION_LAYERS_GIT_TAG"
}

# GFXReconstruct's capture layer, which Step 3 copies into lib/external and
# Step 3c names in share/vulkan/explicit_layer.d, for compatdb's
# vulkan_capture; the default of build-gfxreconstruct.sh.
path_setting GFXRECONSTRUCT_DIST "$BUILD_TOP/gfxreconstruct/dist"
GFXR_LAYER=libVkLayer_gfxreconstruct.dylib
GFXR_MANIFEST=VkLayer_gfxreconstruct.json
# The licences of what the layer is built from, which build-gfxreconstruct.sh
# stages in share/licenses and Step 3c installs there.
GFXR_LICENSES="gfxreconstruct.txt gfxreconstruct-third-party.txt"

# check_gfxreconstruct_build: exit unless build-gfxreconstruct.sh staged the
# capture layer, its manifest and its licences completely from the commit
# redist.env pins. Every bundle carries the layer, so this needs no GPU.
check_gfxreconstruct_build() {
    local f missing=0
    for f in $GFXR_LICENSES; do
        [ -f "$GFXRECONSTRUCT_DIST/share/licenses/$f" ] || missing=1
    done
    if [ "$(cat "$GFXRECONSTRUCT_DIST/COMMIT" 2>/dev/null)" != "$GFXRECONSTRUCT_GIT_COMMIT" ] ||
       [ ! -f "$GFXRECONSTRUCT_DIST/lib/$GFXR_LAYER" ] ||
       [ ! -f "$GFXRECONSTRUCT_DIST/share/vulkan/explicit_layer.d/$GFXR_MANIFEST" ] ||
       [ "$missing" -ne 0 ]; then
        echo "Error: $GFXRECONSTRUCT_DIST has no GFXReconstruct from $GFXRECONSTRUCT_GIT_COMMIT"
        echo "(run build-wine.sh, or bin/build-gfxreconstruct.sh alone)"
        exit 1
    fi
    echo "  GFXReconstruct: $GFXRECONSTRUCT_GIT_TAG"
}

# ── Preflight ───────────────────────────────────────────────────────────
# What a full bundle needs beyond the Wine build, checked before Step 0
# deletes anything.
time_mark "Preflight"
echo "==> Preflight"
check_sdk_floor
check_deps_formulae
check_fex_build
check_wine_sdk
check_wine_mono_pin
check_dxmt_build
check_vkd3d_proton_build
check_mullion_build
check_mesa_build
check_gstreamer_build
check_gfxreconstruct_build
check_sources_published
if [ "$SKIP_SMOKE" -eq 0 ]; then
    check_validation_layers_build
    for arch in $SMOKE_PE_ARCHS x86_64 i686 arm64ec; do
        if [ ! -x "$MINGW_DIR/bin/$arch-w64-mingw32-clang" ]; then
            echo "Error: no $arch-w64-mingw32-clang in $MINGW_DIR/bin (the smoke test needs it)"
            exit 1
        fi
    done
    if [ ! -x "$MINGW_DIR/bin/llvm-dlltool" ]; then
        echo "Error: no llvm-dlltool in $MINGW_DIR/bin (the smoke test needs it)"
        exit 1
    fi
fi
for tool in "llvm-strip:Step 4e needs it" "llvm-objdump:Steps 4d and 4e need it"; do
    if [ ! -x "$MINGW_DIR/bin/${tool%%:*}" ]; then
        echo "Error: no ${tool%%:*} in $MINGW_DIR/bin (${tool#*:})"
        exit 1
    fi
done
if [ ! -x "$MINGW_DIR/bin/llvm-readobj" ]; then
    echo "Error: no llvm-readobj in $MINGW_DIR/bin (Step 4 needs it to tell ARM64X DLLs for the markers)"
    exit 1
fi
# The mingw-w64 texts llvm-mingw installs for each target, the same for
# every one (its build-mingw-w64.sh): the notices of the CRT parts that a
# binary links, winpthreads' licence and mingw-w64's own (ZPL), as
# <staged name>=<file in MINGW_LICENSE_DIR> for stage_licenses.
MINGW_LICENSE_DIR=aarch64-w64-mingw32/share/mingw32
MINGW_LICENSES="COPYING.MinGW-w64-runtime.txt=COPYING.MinGW-w64-runtime.txt
COPYING.winpthreads.txt=COPYING.winpthreads.txt
COPYING.mingw-w64=COPYING"
# The licence texts Step 4c takes from outside the staged dists. Those of
# mtld3d's tarball, the Homebrew kegs and the crates are checked there.
MINGW_LICENSE_FILES=()
for f in $MINGW_LICENSES; do
    MINGW_LICENSE_FILES+=("$MINGW_DIR/$MINGW_LICENSE_DIR/${f#*=}")
done
for f in "$WINE_SRC/LICENSE" "$WINE_SRC/COPYING.LIB" "$WINE_SRC/NOTICES.md" \
         "$MINGW_DIR/LICENSE.TXT" "$REPO_DIR/LICENSE" "${MINGW_LICENSE_FILES[@]}"; do
    if [ ! -s "$f" ]; then
        echo "Error: no licence text $f (Step 4c installs it)"
        exit 1
    fi
done
loader_preflight

time_mark "Step 0: Clean previous bundle"
# ── Step 0: Clean previous bundle ──────────────────────────────────────
# The bundle ships, so it carries no tree marker. Only a directory that looks
# like a bundle, one with a bin/wine, is offered for deletion, and with
# --runtime-dest the runtime-only copy is cleared the same way, so a run that
# fails leaves no copy of an older bundle there. make install writes the tree
# under <dest>/<INSTALL_PREFIX>, which Step 2 moves away and then removes,
# so that directory must not be there already. Everything that refuses runs
# before anything is deleted, and one question covers every deletion.
if [ -e "$DIST_DIR/$INSTALL_TOP" ]; then
    echo "Error: $DIST_DIR/$INSTALL_TOP exists and the staged install would go into it;"
    echo "remove it first if an interrupted run left it"
    exit 1
fi
check_bundle "$WINE_DIR"
# The previous bundle's symbols go too, so a run that fails before Step 4e,
# or one without --symbols, cannot leave them next to a bundle they do not
# belong to. The runtime-only copy gets none. claim_tree without wiping
# refuses a tree that is not symbols, and deletes nothing.
if [ -e "$SYMBOLS_DIR" ]; then
    claim_tree "$SYMBOLS_DIR" symbols
fi
if [ -n "$RUNTIME_DEST" ]; then
    check_bundle "$RUNTIME_WINE_DIR"
    if [ -e "$RUNTIME_SYMBOLS_DIR" ]; then
        claim_tree "$RUNTIME_SYMBOLS_DIR" symbols
    fi
    # Step 6 writes here at the very end, so a destination it cannot write
    # fails now instead.
    if ! mkdir -p "$RUNTIME_DEST" 2>/dev/null || [ ! -w "$RUNTIME_DEST" ]; then
        echo "Error: cannot write to $RUNTIME_DEST, the --runtime-dest directory"
        exit 1
    fi
fi
DOOMED=()
for dir in "$WINE_DIR" "$RUNTIME_WINE_DIR"; do
    if [ -n "$dir" ] && [ -d "$dir" ]; then
        echo "Will delete existing bundle: $dir"
        DOOMED+=("$dir")
    fi
done
if [ ${#DOOMED[@]} -gt 0 ] && [ "$ASSUME_YES" -eq 0 ]; then
    read -r -p "Continue? [y/N] " confirm
    case "$confirm" in
        [yY]) ;;
        *) echo "Aborted."; exit 1 ;;
    esac
fi
if [ ${#DOOMED[@]} -gt 0 ]; then
    remove_tree "${DOOMED[@]}"
fi
if [ "$WITH_SYMBOLS" -eq 1 ]; then
    claim_tree "$SYMBOLS_DIR" symbols 1
elif [ -e "$SYMBOLS_DIR" ]; then
    remove_tree "$SYMBOLS_DIR"
fi
if [ -n "$RUNTIME_SYMBOLS_DIR" ] && [ -e "$RUNTIME_SYMBOLS_DIR" ]; then
    remove_tree "$RUNTIME_SYMBOLS_DIR"
fi
mkdir -p "$DIST_DIR"

# ── Step 1: Staged install ──────────────────────────────────────────────
time_mark "Step 1: Staged install"
cd "$BUILD_DIR"
# A full bundle installs in two parts, which together are `make install`:
# install-lib, all a runtime-only bundle installs, then install-dev. What
# the second adds is noted, for Step 6.
if [ "$RUNTIME_ONLY" -eq 1 ]; then
    echo "==> Step 1: Staged install (runtime only)"
    make install-lib DESTDIR="$DIST_DIR"
else
    echo "==> Step 1: Staged install with DESTDIR"
    make install-lib DESTDIR="$DIST_DIR"
    tree_entries "$DIST_DIR$INSTALL_PREFIX" > "$TMP_DIR/install-lib.list"
    make install-dev DESTDIR="$DIST_DIR"
fi

# ── Step 2: Flatten prefix ──────────────────────────────────────────────
time_mark "Step 2: Flatten prefix"
echo "==> Step 2: Flatten prefix"
mv "$DIST_DIR$INSTALL_PREFIX" "$WINE_DIR"
# Left behind is the empty parent of the prefix (/usr of /usr/local), unless
# a Finder window showing <dest> put a .DS_Store into it.
remove_empty_dir "$DIST_DIR/$INSTALL_TOP"

# ── Step 2b: Tree into the loader app ───────────────────────────────────
# The installed tree moves into wine.app, which make install put in
# lib/wine/<unix>, at APP_TREE, and wine.app to the root of the bundle (see
# APP_TREE in profile.sh): the loader in Contents/MacOS loads ntdll.so from
# the tree there, and ntdll starts Wine processes through Contents/MacOS/wine,
# which it finds from its own directory. Each top directory of the tree gets
# a symlink at the root, so the steps below and everything that uses the
# bundle find the tree where an installed Wine has it. bin/wine, which make
# install fills with Wine's launcher program, becomes a link to the loader:
# it is the path a launcher starts, outside wine.app, so the first process
# stays on the launcher's launch record (check_exec_path_runs). So does
# lib/wine/<unix>/wine, for whatever starts the loader by its path in an
# installed Wine. Every link is relative and stays inside the bundle.
time_mark "Step 2b: Tree into the loader app"
echo "==> Step 2b: Tree into the loader app"
if [ ! -d "$WINE_DIR/lib/wine/$UNIX_DIR/wine.app" ]; then
    echo "Error: make install left no lib/wine/$UNIX_DIR/wine.app (build-wine.sh builds it from"
    echo "Wine's arm64-patched branch at wine-11.23 or later)"
    exit 1
fi
mv "$WINE_DIR/lib/wine/$UNIX_DIR/wine.app" "$APP_DIR"
mkdir -p "$TREE_DIR"
for entry in "$WINE_DIR"/*; do
    name=${entry##*/}
    [ "$name" != wine.app ] || continue
    echo "    $name -> wine.app/$APP_TREE/$name"
    mv "$entry" "$TREE_DIR/$name"
    ln -s "wine.app/$APP_TREE/$name" "$WINE_DIR/$name"
done
rm -f "$TREE_DIR/bin/wine" "$TREE_DIR/lib/wine/$UNIX_DIR/wine"
ln -s ../../../MacOS/wine "$TREE_DIR/bin/wine"
ln -s ../../../../../MacOS/wine "$TREE_DIR/lib/wine/$UNIX_DIR/wine"

# ── Step 2c: x86_64 link libraries ─────────────────────────────────────
# A full bundle carries Wine's link libraries, so it can serve as the Wine
# SDK of PE code built against it. `make install` puts those of the build's
# own PE architectures in place; the x86_64 ones, which an arm64 Wine cannot
# build, come from the Wine SDK build-wine.sh staged, so the bundle offers
# the same set as that SDK. The directory holds nothing else and nothing
# reads it at run time: on an arm64 host ntdll looks for an x64 builtin in
# aarch64-windows, and the loader and setupapi's fake-DLL install only pick
# .dll and .exe files that are PE images.
if [ "$RUNTIME_ONLY" -eq 0 ]; then
    time_mark "Step 2c: x86_64 link libraries"
    echo "==> Step 2c: x86_64 link libraries"
    mkdir -p "$WINE_DIR/lib/wine/x86_64-windows"
    for lib in "$WINE_SDK_DIR"/lib/wine/x86_64-windows/*.a; do
        echo "    x86_64-windows/$(basename "$lib")"
        cp "$lib" "$WINE_DIR/lib/wine/x86_64-windows/"
    done
fi

# ── Step 2d: Graphics tests ─────────────────────────────────────────────
# Wine's graphics, DirectInput and user32 conformance tests (WINE_TESTS in
# wine-tests.sh), x86 code for i386 and x86_64 and, for some, native ARM64
# code, from the Wine SDK, so the bundle's Direct3D, OpenGL, Vulkan and
# DirectInput stack and its display code can be tested with nothing but the
# bundle. `make install` installs no tests. They go into
# lib/wine/tests/<pe-dir>/ under the name of their own machine,
# x86_64-windows and not PE64_DIR, where the 64-bit builtins live: plain
# executables that Wine runs by path, outside the directories it searches
# for modules. Development files only, like the link libraries.
# tests/VERSION, the `wine --version` string of the Wine they were built
# from, goes with them, so the directory taken alone still names its build;
# Step 5 checks it against this bundle's wine. tests/COMPONENTS, the commits
# of TEST_COMPONENTS (test_components), goes with them for the same reason,
# in a file of its own, since mtld3d's conformance runner reads the first
# line of VERSION; Step 5 checks its names and commits.
if [ "$RUNTIME_ONLY" -eq 0 ]; then
    time_mark "Step 2d: Graphics tests"
    echo "==> Step 2d: Graphics tests"
    for pe in $WINE_TEST_PE_DIRS; do
        mkdir -p "$WINE_DIR/lib/wine/tests/$pe"
        for t in $(wine_tests "$pe"); do
            echo "    tests/$pe/${t}_test.exe"
            cp "$WINE_SDK_DIR/lib/wine/tests/$pe/${t}_test.exe" "$WINE_DIR/lib/wine/tests/$pe/"
        done
    done
    echo "    tests/VERSION"
    cp "$WINE_SDK_DIR/lib/wine/tests/VERSION" "$WINE_DIR/lib/wine/tests/"
    echo "    tests/COMPONENTS"
    test_components > "$WINE_DIR/lib/wine/tests/COMPONENTS"
fi

# What a full bundle has beyond a runtime-only one, for Step 6: everything
# install-dev, Step 2c and Step 2d added, as paths in the bundle, and the
# link to the headers at its root. The steps after this one do the same in
# both. The install lists are of the tree, which Step 2b moved into wine.app,
# so the paths of the tree are compared relative to it; what is in only one
# of them is wine.app, which install-lib installed under lib/wine/<unix>.
# A list without the headers or the tests read nothing.
DEV_ONLY="$TMP_DIR/dev-only.list"
if [ "$RUNTIME_ONLY" -eq 0 ]; then
    # The links to the loader Step 2b made are runtime files whatever
    # install-lib installed at their paths.
    (
        set -o pipefail
        tree_entries "$TREE_DIR" | grep -vxF -e bin/wine -e "lib/wine/$UNIX_DIR/wine" \
            > "$TMP_DIR/full.list"
    )
    LC_ALL=C comm -13 "$TMP_DIR/install-lib.list" "$TMP_DIR/full.list" > "$TMP_DIR/dev-tree.list"
    for want in include lib/wine/tests lib/wine/x86_64-windows; do
        if ! grep -qxF "$want" "$TMP_DIR/dev-tree.list"; then
            echo "Error: the list of development files has no $want"
            exit 1
        fi
    done
    {
        echo include
        sed "s|^|wine.app/$APP_TREE/|" "$TMP_DIR/dev-tree.list"
    } | LC_ALL=C sort > "$DEV_ONLY"
fi

# ── Step 3: Bundle dynamic libraries ────────────────────────────────────
# Wine's .so modules dlopen these via @loader_path sonames (patched by
# build-wine.sh). Transitive deps are loaded by dyld from their @loader_path
# install names.
time_mark "Step 3: Bundle dynamic libraries"
echo "==> Step 3: Bundle dynamic libraries"
mkdir -p "$EXT_DIR"

# Direct deps: Wine dlopen's these by soname. build-wine.sh patches their
# sonames in config.h to @loader_path/../../external/<name>, so config.h is
# the authoritative (version-correct) list; resolve each against
# $DEPS_PREFIX/lib, except the Vulkan loader and EGL, which build-mesa.sh
# built for the floor into MESA_DIST. Deduplicated, since one library can
# back several defines.
CONFIG_H="$BUILD_DIR/include/config.h"
if [ ! -f "$CONFIG_H" ]; then
    echo "Error: $CONFIG_H not found (run build-wine.sh first)"
    exit 1
fi
LIBS=()
for name in $(sed -n 's|.*"@loader_path/\.\./\.\./external/\([^"]*\)".*|\1|p' "$CONFIG_H" | sort -u); do
    case "$name" in
        libvulkan.*|libEGL.*) LIBS+=("$MESA_DIST/lib/$name") ;;
        *) LIBS+=("$DEPS_PREFIX/lib/$name") ;;
    esac
done
if [ ${#LIBS[@]} -eq 0 ]; then
    echo "Error: no @loader_path sonames in $CONFIG_H: the build is not"
    echo "relocatable (config.h lost its soname patches). Re-run build-wine.sh."
    exit 1
fi
# Homebrew's "libSDL2" is sdl2-compat, a shim that loads real SDL3 at runtime
# via @loader_path/libSDL3.dylib, so SDL3 must sit beside it in the bundle.
LIBS+=("$DEPS_PREFIX/lib/libSDL3.dylib")
# The Vulkan driver, which the loader opens by the path in its manifest
# (Step 3c). It loads system libraries only, so the walk below adds nothing
# for it or the loader, and the install name and signature steps treat both
# like the rest.
LIBS+=("$MESA_DIST/lib/libvulkan_kosmickrisp.dylib")
# Mesa's gallium library with Zink, which libEGL.1.dylib loads by
# @loader_path, a reference the walk below does not follow. It opens the
# Vulkan loader next to it, in lib/external.
LIBS+=("$MESA_DIST/lib/$MESA_GALLIUM")
# GFXReconstruct's capture layer, which the loader opens by the path in its
# manifest (Step 3c) only for a process compatdb.so names it for. It links
# system libraries only.
LIBS+=("$GFXRECONSTRUCT_DIST/lib/$GFXR_LAYER")

echo "  Copying direct deps..."
MISSED=0
for lib in "${LIBS[@]}"; do
    name=$(basename "$lib")
    if [ -f "$lib" ]; then
        echo "    $name"
        cp -L "$lib" "$EXT_DIR/$name"
    else
        echo "    MISSING: $name from $lib"
        MISSED=1
    fi
done

# Transitive deps: walk the otool -L closure of the libraries where they are
# installed, copying every $DEPS_PREFIX dependency and every @rpath one, until
# no new ones appear. An @rpath dependency is found the way dyld finds it
# for the installed library, through that library's LC_RPATH entries
# (rpath_dep_source); Homebrew links some libraries that way, such as
# brotli's, whose libbrotlidec loads @rpath/libbrotlicommon.1.dylib with the
# entry @loader_path/../lib. The walk reads the originals because those
# entries only resolve from there. Line 2 of otool -L is the dylib's own
# install name, not a dependency, so skip it.
echo "  Copying transitive deps..."
WALK=("${LIBS[@]}")
i=0
while [ $i -lt ${#WALK[@]} ]; do
    src="${WALK[$i]}"
    i=$((i + 1))
    # A direct dep that is missing was reported above.
    [ -f "$src" ] || continue
    for dep in $(otool -L "$src" | tail -n +3 | awk '{print $1}'); do
        case "$dep" in
            "$DEPS_PREFIX"/*) depsrc="$dep" ;;
            @rpath/*) depsrc=$(rpath_dep_source "$dep" "$src") ;;
            *) continue ;;
        esac
        depname=$(basename "$dep")
        if [ -f "$EXT_DIR/$depname" ]; then
            :
        elif [ -f "$depsrc" ]; then
            echo "    $depname (needed by $(basename "$src"))"
            cp -L "$depsrc" "$EXT_DIR/$depname"
            WALK+=("$depsrc")
        else
            echo "    MISSING: $depname (needed by $(basename "$src")) from $depsrc"
            MISSED=1
        fi
    done
done
if [ $MISSED -ne 0 ]; then
    echo "Error: required libraries are missing, bundle would not be self-contained"
    exit 1
fi

# GStreamer, which winegstreamer.so links (Wine's configure found it through
# the .pc files in GSTREAMER_DIST): its libraries and those of glib and
# FFmpeg go into lib/external, its plugins into lib/external/gstreamer-1.0,
# where GStreamer looks for them next to libgstreamer-1.0 and where ntdll
# points GST_PLUGIN_SYSTEM_PATH_1_0. build-gstreamer.sh staged them with
# their references to each other as @loader_path names and signed, so the
# walk above does not follow them. The loops below give the libraries
# @loader_path/<name> as their own install names, in place of the path
# winegstreamer.so loads them by, and sign them again, like every library in
# lib/external; the plugins stay as staged. A name that a Homebrew library
# already took would be two libraries under one name.
echo "  Copying GStreamer..."
for lib in "$GSTREAMER_DIST"/lib/*.dylib; do
    [ -L "$lib" ] && continue
    name=$(basename "$lib")
    if [ -e "$EXT_DIR/$name" ]; then
        echo "Error: GStreamer's $name has the name of a library Step 3 already copied"
        exit 1
    fi
    cp "$lib" "$EXT_DIR/"
done
mkdir -p "$EXT_DIR/gstreamer-1.0"
cp "$GSTREAMER_DIST"/lib/gstreamer-1.0/*.dylib "$EXT_DIR/gstreamer-1.0/"
echo "    $(ls "$GSTREAMER_DIST"/lib/gstreamer-1.0/*.dylib | wc -l | tr -d ' ') plugins in lib/external/gstreamer-1.0"
chmod +w "$EXT_DIR"/*.dylib

# Fix install names so bundled dylibs reference each other via @loader_path,
# the @rpath ones included. Then drop every LC_RPATH entry that does not
# name a directory inside the bundle, such as Homebrew's @loader_path/../lib,
# which from lib/external would point at the bundle's parent or at nothing,
# so that nothing is looked up outside the bundle through them.
echo "  Fixing install names..."
for dylib in "$EXT_DIR"/*.dylib; do
    name=$(basename "$dylib")
    install_name_tool -id "@loader_path/$name" "$dylib"
    for dep in $(otool -L "$dylib" | tail -n +2 | awk '{print $1}'); do
        case "$dep" in
            "$DEPS_PREFIX"/*|@rpath/*)
                depname=$(basename "$dep")
                if [ -f "$EXT_DIR/$depname" ]; then
                    install_name_tool -change "$dep" "@loader_path/$depname" "$dylib"
                fi
                ;;
        esac
    done
    for rp in $(rpath_entries "$dylib"); do
        case "$rp" in
            @loader_path|@loader_path/*)
                if dir_in_bundle "$EXT_DIR${rp#@loader_path}"; then continue; fi
                ;;
        esac
        echo "    $name: dropping the LC_RPATH entry $rp"
        install_name_tool -delete_rpath "$rp" "$dylib"
    done
done

# install_name_tool breaks the signature Homebrew's linker gave each dylib,
# and arm64 code with a broken signature is killed on load. An ad-hoc
# signature is enough for a library the signed loader loads: the loader runs
# with library validation disabled (LOADER_RUNTIME_ENTITLEMENTS).
echo "  Re-signing the relinked dylibs ad hoc..."
for dylib in "$EXT_DIR"/*.dylib; do
    codesign --force --sign - "$dylib" 2>/dev/null
done

# winegstreamer.so is the one Wine module that links libraries outside the
# system instead of loading them by soname: GStreamer's and glib's, by the
# install names GSTREAMER_DIST gave them, @loader_path/../../external/<name>,
# which from lib/wine/aarch64-unix name the copies above. Wine links its
# modules without room in their headers for longer names, so the references
# cannot be rewritten here; one by any other name is a module linked against
# another GStreamer or an older dist, and stops the step.
gst_so="$unixdir/winegstreamer.so"
if [ ! -f "$gst_so" ]; then
    echo "Error: no $UNIX_DIR/winegstreamer.so; Wine was built without GStreamer (run build-wine.sh,"
    echo "which asks for --clean when its tree was configured without it)"
    exit 1
fi
for dep in $(otool -L "$gst_so" | tail -n +2 | awk '{print $1}'); do
    case "$dep" in
        /usr/lib/*|/System/Library/*|@rpath/*) continue ;;
        @loader_path/../../external/*) [ -f "$EXT_DIR/${dep#@loader_path/../../external/}" ] && continue ;;
    esac
    echo "Error: winegstreamer.so loads $dep, which is not a library of lib/external;"
    echo "it was linked against another GStreamer than GSTREAMER_DIST's (run build-wine.sh)"
    exit 1
done
echo "  winegstreamer.so loads GStreamer from lib/external."

# ── Step 3b: Remove Wine's D3D12 ────────────────────────────────────────
# Wine's own D3D12 (d3d12.dll and d3d12core.dll, on vkd3d) is never shipped.
# D3D12 comes from vkd3d-proton instead, whose DLLs Step 4 puts into the
# dxmt tree, next to DXMT's dxgi.dll, which presents its swapchains, or
# from Mullion, in a tree of its own. Both are 64-bit only, so a 32-bit process
# gets no d3d12.dll on any tree. The wined3d tree has no D3D12, so under
# dxgi=wined3d d3d12.dll does not load.
# d3d10core stays: the Direct3D trees of Step 4 take it over.
time_mark "Step 3b: D3D12 removal"
echo "==> Step 3b: Remove Wine's D3D12"
DEAD=(i386-windows/d3d12.dll i386-windows/d3d12core.dll
      "$PE64_DIR/d3d12.dll" "$PE64_DIR/d3d12core.dll")
for dead in "${DEAD[@]}"; do
    if [ -e "$WINE_DIR/lib/wine/$dead" ]; then
        echo "    $dead"
        rm -f "$WINE_DIR/lib/wine/$dead"
    fi
done

# ── Step 3c: Vulkan manifests ───────────────────────────────────────────
# The loader finds KosmicKrisp through its manifest in share/vulkan/icd.d,
# the directory ntdll names in VK_DRIVER_FILES unless the caller set that
# variable. The manifest build-mesa.sh staged names the driver relative to
# MESA_DIST's layout; here it is pointed at lib/external, again relative to
# the manifest, which is how the loader reads a relative library_path, so the
# bundle stays relocatable.
time_mark "Step 3c: Vulkan manifests"
echo "==> Step 3c: Vulkan manifests"
ICD_DIR="$WINE_DIR/share/vulkan/icd.d"
ICD="$ICD_DIR/kosmickrisp_mesa_icd.aarch64.json"
ICD_LIBRARY=../../../lib/external/libvulkan_kosmickrisp.dylib
mkdir -p "$ICD_DIR"
cp "$MESA_DIST/share/vulkan/icd.d/$(basename "$ICD")" "$ICD"
plutil -replace ICD.library_path -string "$ICD_LIBRARY" "$ICD"
if [ "$(plutil -extract ICD.library_path raw -o - "$ICD")" != "$ICD_LIBRARY" ]; then
    echo "Error: $(basename "$ICD") does not name $ICD_LIBRARY after rewriting it"
    exit 1
fi
echo "    share/vulkan/icd.d/$(basename "$ICD") -> $ICD_LIBRARY"
# GFXReconstruct's capture layer, the same way: its manifest names the layer
# in lib/external relative to share/vulkan/explicit_layer.d. The loader
# searches no directory of the bundle for layers, and an explicit layer
# loads only when named, so it stays out of every process that compatdb.so
# does not give vulkan_capture (VK_ADD_LAYER_PATH and VK_INSTANCE_LAYERS).
GFXR_LAYER_DIR="$WINE_DIR/share/vulkan/explicit_layer.d"
GFXR_LIBRARY="../../../lib/external/$GFXR_LAYER"
mkdir -p "$GFXR_LAYER_DIR"
# sed rather than plutil, which writes the keys in another order: the loader
# counts every key after "layer" as one more layer node, and with
# file_format_version behind it refuses the file and the layer.
sed "s|\"library_path\": \"[^\"]*\"|\"library_path\": \"$GFXR_LIBRARY\"|" \
    "$GFXRECONSTRUCT_DIST/share/vulkan/explicit_layer.d/$GFXR_MANIFEST" > "$GFXR_LAYER_DIR/$GFXR_MANIFEST"
if [ "$(plutil -extract layer.library_path raw -o - "$GFXR_LAYER_DIR/$GFXR_MANIFEST")" != "$GFXR_LIBRARY" ]; then
    echo "Error: $GFXR_MANIFEST does not name $GFXR_LIBRARY after rewriting it"
    exit 1
fi
echo "    share/vulkan/explicit_layer.d/$GFXR_MANIFEST -> $GFXR_LIBRARY"
# Its licences, and those of what it links statically, beside the others.
mkdir -p "$WINE_DIR/share/licenses"
for f in $GFXR_LICENSES; do
    cp "$GFXRECONSTRUCT_DIST/share/licenses/$f" "$WINE_DIR/share/licenses/$f"
done
echo "    share/licenses: $GFXR_LICENSES"

# ── Step 4: Direct3D backends ───────────────────────────────────────────
# Direct3D comes from third-party implementations that talk to Metal
# directly, plus Wine's own wined3d as the fallback for each: DXMT for D3D10
# and D3D11, and mtld3d for D3D9 and D3D8. D3D12 is vkd3d-proton on
# Vulkan in the dxmt tree, with no wined3d fallback. The D3D12 of Mullion, a
# fork of DXMT, is a tree of the family d3d12, which a rule puts before the
# dxmt tree. The trees are DXGI_IMPLS, D3D12_IMPLS, D3D9_IMPLS and D3D8_IMPLS
# in profile.sh. Every one lives in its own tree under
# lib/wine/<family>/<impl>, with <pe64>-windows,
# i386-windows and, where it has a unix half, <unix> subdirectories; a d3d8
# tree has i386-windows only, the d3d12 tree no i386-windows. The default dirs hold only fake-module
# markers, and compatdb.so (Step 4b) picks the trees of each process.
# DDraw stays on wined3d only. Nothing below rewrites install names, re-signs,
# or walks the otool closure.
time_mark "Step 4: Direct3D backends"
echo "==> Step 4: Direct3D backends"

# Every download is fetched (or taken from the cache) before anything is
# installed, so a bad pin fails the run before the tree is half-modified.
# DXMT, vkd3d-proton and Mullion are what build-dxmt.sh,
# build-vkd3d-proton.sh and build-mullion.sh staged, as the preflight
# checked.
echo "  Fetching artifacts into $CACHE_DIR..."
if in_list mtld3d "$D3D9_IMPLS"; then
    MTLD3D_TAR=$(fetch "$MTLD3D_URL" "$MTLD3D_SHA256")
fi
ICON_FONT_TTF=$(fetch "$UNO_FLUENT_ICONS_URL" "$UNO_FLUENT_ICONS_SHA256")
WINE_MONO_TAR=$(fetch "$WINE_MONO_URL" "$WINE_MONO_SHA256")

WINEBUILD="$BUILD_DIR/tools/winebuild/winebuild"
d3d64="$WINE_DIR/lib/wine/$PE64_DIR"
d3d32="$WINE_DIR/lib/wine/i386-windows"
tree="$WINE_DIR/lib/wine/dxgi"
d3d12tree="$WINE_DIR/lib/wine/d3d12"
d3d9tree="$WINE_DIR/lib/wine/d3d9"
d3d8tree="$WINE_DIR/lib/wine/d3d8"

# wined3d (both arches): Wine's own dxgi/d3d10/d3d10core/d3d11/d3d10_1 from the
# build tree. No d3d12 (Step 3b); wined3d.dll itself stays in the default dir
# (the engine, shared, reached by fall-through).
if in_list wined3d "$DXGI_IMPLS"; then
    echo "  Building dxgi/wined3d from the Wine build..."
    for arch in i386-windows "$PE64_DIR"; do
        dest="$tree/wined3d/$arch"
        mkdir -p "$dest"
        for dll in dxgi d3d10 d3d10core d3d11 d3d10_1; do
            src="$BUILD_DIR/dlls/$dll/$arch/$dll.dll"
            if [ ! -f "$src" ]; then
                echo "Error: $src not found (run build-wine.sh first)"
                exit 1
            fi
            cp "$src" "$dest/"
        done
    done
fi

if in_list dxmt "$DXGI_IMPLS"; then
    # What build-dxmt.sh staged in DXMT_DIST, as the preflight checked.
    echo "  Installing DXMT..."
    echo "    $DXMT_DIST"

    # dxmt tree: DXMT's dxgi/d3d10core/d3d11/winemetal plus Wine's
    # d3d10/d3d10_1, for both arches. DXMT's 64-bit DLLs are ARM64X, like
    # Wine's in that directory, and go into the 64-bit dir, aarch64-windows,
    # where an x64 process (run as ARM64EC) and a native ARM64 one both look
    # for them. The single winemetal.so stays in the default unix dir, where
    # its @rpath finds winemac.so and ntdll.so, and serves the i386 PE
    # modules too through its wow64 entry points; the tree links to it.
    # nvngx.dll and nvapi64.dll, 64-bit only, start only in a process the
    # compatdb key nvext turned DXMT's NVIDIA extensions on for
    # (check_nvext_runs).
    dx64="$tree/dxmt/$PE64_DIR"
    dxu="$tree/dxmt/$UNIX_DIR"
    dx32="$tree/dxmt/i386-windows"
    mkdir -p "$dx64" "$dxu" "$dx32"
    cp "$DXMT_DIST/$UNIX_DIR/winemetal.so" "$unixdir/"
    cp "$DXMT_DIST/$PE64_DIR/dxgi.dll" \
       "$DXMT_DIST/$PE64_DIR/d3d10core.dll" \
       "$DXMT_DIST/$PE64_DIR/d3d11.dll" \
       "$DXMT_DIST/$PE64_DIR/winemetal.dll" \
       "$DXMT_DIST/$PE64_DIR/nvngx.dll" \
       "$DXMT_DIST/$PE64_DIR/nvapi64.dll" \
       "$dx64/"
    cp "$BUILD_DIR/dlls/d3d10/$PE64_DIR/d3d10.dll"     "$dx64/"
    cp "$BUILD_DIR/dlls/d3d10_1/$PE64_DIR/d3d10_1.dll" "$dx64/"
    ln -sf "../../../$UNIX_DIR/winemetal.so" "$dxu/winemetal.so"
    cp "$DXMT_DIST"/i386-windows/dxgi.dll \
       "$DXMT_DIST"/i386-windows/d3d10core.dll \
       "$DXMT_DIST"/i386-windows/d3d11.dll \
       "$DXMT_DIST"/i386-windows/winemetal.dll \
       "$dx32/"
    cp "$BUILD_DIR/dlls/d3d10/i386-windows/d3d10.dll"     "$dx32/"
    cp "$BUILD_DIR/dlls/d3d10_1/i386-windows/d3d10_1.dll" "$dx32/"

    # D3D12 in the same tree: vkd3d-proton's d3d12/d3d12core, ARM64X like
    # DXMT's, as build-vkd3d-proton.sh staged them in VKD3D_PROTON_DIST. D3D12
    # is 64-bit only: no tree has an i386 d3d12.dll. A D3D12 game creates its
    # swapchain through this tree's dxgi.dll, which presents vkd3d-proton's
    # Vulkan swapchain, so the two only work together and never go into the
    # wined3d tree.
    echo "  Installing vkd3d-proton..."
    echo "    $VKD3D_PROTON_DIST"
    cp "$VKD3D_PROTON_DIST/$PE64_DIR/d3d12.dll" \
       "$VKD3D_PROTON_DIST/$PE64_DIR/d3d12core.dll" \
       "$dx64/"
fi

if in_list mullion "$D3D12_IMPLS"; then
    # What build-mullion.sh staged in MULLION_DIST, as the preflight checked
    # (MULLION_FILES). Its mullionmetal.so is a file of the tree: Wine loads
    # the unix library of a builtin from beside the DLL, which here is the
    # tree's own unix dir.
    echo "  Installing Mullion's D3D12..."
    echo "    $MULLION_DIST"
    for f in $MULLION_FILES; do
        mkdir -p "$d3d12tree/mullion/${f%/*}"
        cp "$MULLION_DIST/$f" "$d3d12tree/mullion/$f"
    done
fi

# D3D9, the second family: mtld3d and Wine's own. mtld3d's d3d9.dll bridges
# to its mtld3d.dll, whose unix half is a single mtld3d.so that also serves
# the i386 PE through its wow64 entry points. wined3d's d3d9.dll needs only
# wined3d.dll, which stays in the default dir.
if in_list mtld3d "$D3D9_IMPLS"; then
    # mtld3d's tarball mirrors the lib/wine layout under wine/: i386 and
    # ARM64X builds of d3d9.dll and mtld3d.dll, and one mtld3d.so in
    # aarch64-unix. The ARM64X DLLs, in its aarch64-windows, go into the
    # 64-bit dir, like DXMT's, so an x64 game loads their ARM64EC half and a
    # native ARM64 program their ARM64 half, and compatdb.so gives both
    # mtld3d. They have to be ARM64X for that, which check_trees_arm64x
    # checks with every other tree before the markers are stamped. Its
    # i386-windows also has a d3d8.dll, a Direct3D 8 frontend that imports
    # d3d9.dll and mtld3d.dll, which goes into the d3d8/mtld3d tree. It has
    # no 64-bit d3d8.dll. compatdb.so gives a process that tree only when
    # its d3d9 tree is mtld3d too, so the frontend's imports resolve to
    # mtld3d's. The tarball's native/ holds unmarked d3d9.dll and d3d8.dll
    # builds for a native override and is not used: the trees load as
    # builtins. Its prefix-markers/ holds the syswow64 and system32-arm64
    # placeholders for installs into an existing prefix and is not used
    # either: the prefixes this bundle creates get their markers from
    # wine.inf's wildcard over the default dirs (stamped below).
    echo "  Installing mtld3d..."
    mkdir -p "$TMP_DIR/mtld3d"
    tar xf "$MTLD3D_TAR" -C "$TMP_DIR/mtld3d"
    MTLD3D_SRC="$TMP_DIR/mtld3d/wine"
    if [ ! -d "$MTLD3D_SRC" ]; then
        echo "Error: $(basename "$MTLD3D_TAR") has no wine/ directory"
        exit 1
    fi
    for arch in i386-windows "$PE64_DIR"; do
        for dll in d3d9 mtld3d; do
            if [ ! -f "$MTLD3D_SRC/$arch/$dll.dll" ]; then
                echo "Error: $(basename "$MTLD3D_TAR") has no $arch/$dll.dll"
                exit 1
            fi
        done
        mkdir -p "$d3d9tree/mtld3d/$arch"
        cp "$MTLD3D_SRC/$arch/d3d9.dll" "$MTLD3D_SRC/$arch/mtld3d.dll" \
           "$d3d9tree/mtld3d/$arch/"
    done
    mkdir -p "$d3d9tree/mtld3d/$UNIX_DIR"
    cp "$MTLD3D_SRC/$UNIX_DIR/mtld3d.so" "$d3d9tree/mtld3d/$UNIX_DIR/"
    if in_list mtld3d "$D3D8_IMPLS"; then
        if [ ! -f "$MTLD3D_SRC/i386-windows/d3d8.dll" ]; then
            echo "Error: $(basename "$MTLD3D_TAR") has no i386-windows/d3d8.dll"
            exit 1
        fi
        mkdir -p "$d3d8tree/mtld3d/i386-windows"
        cp "$MTLD3D_SRC/i386-windows/d3d8.dll" "$d3d8tree/mtld3d/i386-windows/"
    fi
fi
if in_list wined3d "$D3D9_IMPLS"; then
    for arch in i386-windows "$PE64_DIR"; do
        mkdir -p "$d3d9tree/wined3d/$arch"
        src="$BUILD_DIR/dlls/d3d9/$arch/d3d9.dll"
        if [ ! -f "$src" ]; then
            echo "Error: $src not found (run build-wine.sh first)"
            exit 1
        fi
        cp "$src" "$d3d9tree/wined3d/$arch/"
    done
fi

# D3D8, i386 only: Wine's d3d8.dll needs only wined3d.dll, which stays in the
# default dir. Wine builds no 64-bit d3d8.dll here, so there is no 64-bit
# tree and no 64-bit marker.
if in_list wined3d "$D3D8_IMPLS"; then
    mkdir -p "$d3d8tree/wined3d/i386-windows"
    src="$BUILD_DIR/dlls/d3d8/i386-windows/d3d8.dll"
    if [ ! -f "$src" ]; then
        echo "Error: $src not found (run build-wine.sh first)"
        exit 1
    fi
    cp "$src" "$d3d8tree/wined3d/i386-windows/"
fi

# ── Direct3D: fake-module markers in the default dirs ───────────────────
# The default <arch>-windows dirs ship NO real Direct3D. compatdb.so always
# loads and prepends the trees of the values a process gets (the arch
# default, or a database override) via prepend_dll_path, and nothing is ever
# removed. Every module any tree of a family
# supplies is therefore taken out of the default dir (Wine's own copies from
# `make install`) and replaced by a fake-module marker. wineboot's 11,,*
# wildcard stamps a system32/syswow64 placeholder for each, which is what
# lets the prepended tree supply the real DLL (a builtin will not load
# without its placeholder). Each marker is made with `--dll` naming the real
# DLL of the first tree in the order of DXGI_IMPLS, D3D12_IMPLS, D3D9_IMPLS
# or D3D8_IMPLS that has it, but winebuild does not copy that DLL's exports into a fake
# module: the marker has no export table, and none is needed, since the
# loader only checks that the placeholder is there and which machine it says
# before it loads the real DLL. In i386-windows every marker is i386. In the 64-bit
# dir the placeholder's machine decides which module the loader accepts, and
# one placeholder serves every process and every tree of the family:
#  - An x64 process, which runs as ARM64EC, accepts an AMD64 placeholder, and
#    an ARM64 one only when its load config carries ARM64EC (CHPE) metadata.
#    A native ARM64 process rejects an AMD64 placeholder with error 193.
#  - An AMD64 placeholder makes the loader take the x64 view of the real
#    module, an ARM64 one lets the view follow the main image, so behind an
#    ARM64 placeholder with that metadata an ARM64X module serves both kinds
#    of process, each from its own half.
# So every 64-bit name gets such a hybrid marker (winebuild -marm64x), and
# every 64-bit DLL of every tree has to be ARM64X, which check_trees_arm64x
# makes sure of first. An AMD64 marker, which a native ARM64 program cannot
# get past (docs/internals.md, Limitations), is no longer stamped: compatdb.so
# gives native ARM64 programs these trees too. Step 5 checks every marker's
# machine. An arm64 winebuild has no default PE target, hence the explicit
# -b.
time_mark "Step 4: fake-module markers"
check_trees_arm64x
echo "  Stamping fake-module markers in the default dirs..."
mark() { # <out-dir> <arch-dir> <real-dll> <name>
    if [ "$2" = i386-windows ]; then
        "$WINEBUILD" --fake-module -o "$1/$4.dll" -b i686-windows --dll "$3"
    else
        "$WINEBUILD" --fake-module -o "$1/$4.dll" -b aarch64-windows -marm64x --dll "$3"
    fi
}
for family in dxgi d3d12 d3d9 d3d8; do
    impls=$(family_impls "$family")
    for arch in i386-windows "$PE64_DIR"; do
        if [ "$arch" = i386-windows ]; then default="$d3d32"; else default="$d3d64"; fi
        for dll in $(family_dlls "$family" "$arch"); do
            rm -f "$default/$dll.dll"
            for impl in $impls; do
                real="$WINE_DIR/lib/wine/$family/$impl/$arch/$dll.dll"
                if [ -f "$real" ]; then mark "$default" "$arch" "$real" "$dll"; break; fi
            done
        done
    done
done

# ── Step 4b: Compat database ────────────────────────────────────────────
# compatdb.so is what turns the trees above into a working Direct3D: ntdll
# dlopens <ntdll_dir>/compatdb.so in every process and the library prepends
# the trees of its dxgi and d3d9 keys, and in an i386 process of d3d8, chosen
# per process from its built-in rules
# plus whatever WINE_COMPATDB and the file WINE_COMPATDB_FILE names carry.
# Built here from the compatdb/ crate for RUST_TARGET.
time_mark "Step 4b: Compat database"
echo "==> Step 4b: Compat database"
build_compatdb

# ── Step 4c: Icon font, Wine Mono and licences ──────────────────────────
# Windows' icon fonts, which programs name for their window controls and
# toolbars, have no copy in Wine. This replacement goes into the data
# directory: win32u loads every font there and lists it in the Fonts key
# dwrite reads. wine.inf aliases the Windows names to its family.
time_mark "Step 4c: Icon font, Wine Mono and licences"
echo "==> Step 4c: Icon font, Wine Mono and licences"
ICON_FONT="share/wine/fonts/$(basename "$ICON_FONT_TTF")"
ICON_FONT_LICENSE="share/licenses/uno-fluent-icons.txt"
LICENSES_DIR="$WINE_DIR/share/licenses"
mkdir -p "$WINE_DIR/share/wine/fonts" "$LICENSES_DIR"
cp "$ICON_FONT_TTF" "$WINE_DIR/$ICON_FONT"
cp "$REPO_DIR/licenses/uno-fluent-icons.txt" "$WINE_DIR/$ICON_FONT_LICENSE"

# Wine Mono, Wine's .NET Framework runtime, as its release tarball has it, in
# WINE_MONO_DIR under the data directory, where mscoree looks for it
# (get_mono_path_datadir in dlls/mscoree/metahost.c). The tarball for ARM64
# hosts holds the runtime of each arch a process can have; mscoree loads
# bin/libmono-2.0-<arch>.dll, x86_64 in an x86_64 (ARM64EC) process. When
# wineboot registers mscoree in a prefix, it installs the release's
# support/winemono-support.msi there, which writes the .NET Framework keys
# and files installers look for (docs/internals.md, Wine Mono).
mkdir -p "$WINE_DIR/share/wine/mono"
tar xf "$WINE_MONO_TAR" -C "$WINE_DIR/share/wine/mono"
if [ "$(ls -A "$WINE_DIR/share/wine/mono")" != "${WINE_MONO_DIR##*/}" ]; then
    echo "Error: $(basename "$WINE_MONO_TAR") holds more than ${WINE_MONO_DIR##*/}/:"
    ls -A "$WINE_DIR/share/wine/mono"
    exit 1
fi
for f in bin/libmono-2.0-x86.dll bin/libmono-2.0-x86_64.dll bin/libmono-2.0-arm64.dll \
         support/winemono-support.msi; do
    if [ ! -f "$WINE_DIR/$WINE_MONO_DIR/$f" ]; then
        echo "Error: $(basename "$WINE_MONO_TAR") has no ${WINE_MONO_DIR##*/}/$f"
        exit 1
    fi
done
cp "$REPO_DIR/licenses/wine-mono.txt" "$WINE_DIR/$WINE_MONO_LICENSE"
echo "    $WINE_MONO_DIR: $(find "$WINE_DIR/$WINE_MONO_DIR" -type f | wc -l | tr -d ' ') files"

# The licence texts of everything else the bundle ships, one directory per
# component in share/licenses (GFXReconstruct's are in Step 3c, the icon
# font's and Wine Mono's above):
#  - wine/: Wine's licence and NOTICES.md, the notices of the code Wine
#    imported (its libs/ among them), from WINE_SRC, which the build is of.
#  - fex/, mesa/, vulkan-loader/, vulkan-headers/, gstreamer/, dxmt/,
#    vkd3d-proton/, mullion/: what each build script staged out of its
#    pinned tree, with those of what the component links statically (the
#    preflight checked they are there).
#  - mtld3d/: the LICENSE of its release tarball.
#  - llvm-mingw/: the licence of the LLVM runtime (libc++, libunwind,
#    compiler-rt) and the mingw-w64 texts (MINGW_LICENSES) of the CRT and
#    winpthreads, which llvm-mingw links into the PE files built outside
#    Wine (vkd3d-proton links winpthreads).
#  - homebrew/<formula>/: the licence files at the top of the keg of each
#    Homebrew library Step 3 copied (install_keg_licenses).
#  - mach9/ and compatdb/: Mach9's own licence, which covers compatdb.so,
#    and those of Rust's standard library and the crates compatdb.so is
#    built from (bin/rust-licenses.sh).
#  - SOURCES.md: the source notice of the components under a GNU licence,
#    written last from this repository, the Wine source, the dists, the
#    Wine Mono pin and the kegs (write_source_notice).
# LICENSE_WANT collects the texts and directories Step 5 checks.
#
# DIST_LICENSES names, by its staged name, every text the build scripts'
# lists stage (and the llvm.txt of DXMT and Mullion), so a text dropped from a list fails
# Step 5; a new entry in a list goes here too. COMPATDB_CRATES names the
# crates compatdb.so is built from, whose directories rust-licenses.sh names
# <crate>-<version>; a change to compatdb's dependencies goes here too.
DIST_LICENSES="fex/fex.txt fex/cephes.txt fex/fmt.txt fex/range-v3.txt
fex/rpmalloc.txt fex/softfloat.txt fex/tiny-json.txt fex/unordered_dense.txt
fex/xxhash.txt
mesa/license.rst mesa/licenses
vulkan-loader/LICENSE.txt vulkan-loader/LICENSES
vulkan-headers/LICENSE.md vulkan-headers/LICENSES
gstreamer/gstreamer.txt gstreamer/gst-plugins-base.txt
gstreamer/gst-plugins-good.txt gstreamer/gst-plugins-ugly.txt
gstreamer/gst-plugins-bad.txt gstreamer/gst-libav.txt gstreamer/ffmpeg.md
gstreamer/ffmpeg-COPYING.LGPLv2.1 gstreamer/glib.txt gstreamer/glib-LICENSES
gstreamer/libffi.txt gstreamer/pcre2.md gstreamer/proxy-libintl.txt
dxmt/LICENSE dxmt/COPYING.LIB dxmt/LICENSE.OLD dxmt/dxvk.LICENSE
dxmt/dxbcparser.txt dxmt/nvapi.txt dxmt/llvm.txt
vkd3d-proton/LICENSE vkd3d-proton/COPYING vkd3d-proton/dxil-spirv.txt
vkd3d-proton/dxbc-spirv.txt vkd3d-proton/glslang-spvbuilder.txt
vkd3d-proton/bc-decoder.txt vkd3d-proton/spirv-headers.txt
vkd3d-proton/dxil-spirv-spirv-headers.txt
vkd3d-proton/dxbc-spirv-spirv-headers.txt vkd3d-proton/vulkan-headers.md
vkd3d-proton/vulkan-headers-LICENSES
mullion/LICENSE mullion/dxmt.txt mullion/dxmt-mit.txt mullion/dxvk.LICENSE
mullion/dxbcparser.txt mullion/nvapi.txt mullion/llvm.txt"
COMPATDB_CRATES="libc mach2"
LICENSE_WANT=()
stage_licenses "$WINE_SRC" "$LICENSES_DIR/wine" "LICENSE=LICENSE
COPYING.LIB=COPYING.LIB
NOTICES.md=NOTICES.md"
LICENSE_WANT+=("share/licenses/wine/LICENSE" "share/licenses/wine/COPYING.LIB" "share/licenses/wine/NOTICES.md")
for entry in "$FEX_DIST:fex" "$MESA_DIST:mesa" "$MESA_DIST:vulkan-loader" \
             "$MESA_DIST:vulkan-headers" "$GSTREAMER_DIST:gstreamer" \
             "$DXMT_DIST:dxmt" "$VKD3D_PROTON_DIST:vkd3d-proton" "$MULLION_DIST:mullion"; do
    cp -R "${entry%%:*}/share/licenses/${entry#*:}" "$LICENSES_DIR/"
done
for rel in $DIST_LICENSES; do
    LICENSE_WANT+=("share/licenses/$rel")
done
if in_list mtld3d "$D3D9_IMPLS"; then
    stage_licenses "$TMP_DIR/mtld3d" "$LICENSES_DIR/mtld3d" "LICENSE=LICENSE"
    LICENSE_WANT+=("share/licenses/mtld3d/LICENSE")
fi
stage_licenses "$MINGW_DIR" "$LICENSES_DIR/llvm-mingw" "LICENSE.TXT=LICENSE.TXT"
stage_licenses "$MINGW_DIR/$MINGW_LICENSE_DIR" "$LICENSES_DIR/llvm-mingw" "$MINGW_LICENSES"
LICENSE_WANT+=("share/licenses/llvm-mingw/LICENSE.TXT")
for f in $MINGW_LICENSES; do
    LICENSE_WANT+=("share/licenses/llvm-mingw/${f%%=*}")
done
NOTICE_KEGS=()
install_keg_licenses "${WALK[@]}"
stage_licenses "$REPO_DIR" "$LICENSES_DIR/mach9" "LICENSE=LICENSE"
LICENSE_WANT+=("share/licenses/mach9/LICENSE")
"$SCRIPT_DIR/rust-licenses.sh" "$LICENSES_DIR/compatdb" "$RUST_TARGET" compatdb
LICENSE_WANT+=("share/licenses/compatdb/rust-std/COPYRIGHT-library.html")
# A crate rust-licenses.sh did not stage leaves the pattern itself in
# LICENSE_WANT, which Step 5 then reports.
for crate in $COMPATDB_CRATES; do
    for d in "$LICENSES_DIR/compatdb/$crate"-[0-9]*; do
        LICENSE_WANT+=("share/licenses/compatdb/${d##*/}")
    done
done
write_source_notice

# ── Step 4d: FEX ────────────────────────────────────────────────────────
# FEX as build-fex.sh staged it in FEX_DIST, as the preflight checked: its
# emulator DLLs and their unix halves. Wine loads its x86 emulators as
# xtajit.dll (i386 under WoW64) and xtajit64.dll (x86_64 as ARM64EC) unless
# the registry names others, so FEX's DLLs are installed under their own
# names and as those two, replacing the stubs `make install` put there.
time_mark "Step 4d: FEX"
echo "==> Step 4d: FEX"
echo "    $FEX_DIST"
fexpe="$FEX_DIST/$PE64_DIR"
fexunix="$FEX_DIST/$UNIX_DIR"
echo "    $PE64_DIR/libwow64fex.dll, xtajit.dll"
cp "$fexpe/libwow64fex.dll" "$WINE_DIR/lib/wine/$PE64_DIR/"
cp "$fexpe/libwow64fex.dll" "$WINE_DIR/lib/wine/$PE64_DIR/xtajit.dll"
echo "    $PE64_DIR/libarm64ecfex.dll, xtajit64.dll"
cp "$fexpe/libarm64ecfex.dll" "$WINE_DIR/lib/wine/$PE64_DIR/"
cp "$fexpe/libarm64ecfex.dll" "$WINE_DIR/lib/wine/$PE64_DIR/xtajit64.dll"
echo "    $UNIX_DIR/libwow64fex.so, libarm64ecfex.so"
cp "$fexunix/libwow64fex.so" "$fexunix/libarm64ecfex.so" "$unixdir/"
check_fex_save_slots "$fexpe/libwow64fex.dll" "$fexpe/libarm64ecfex.dll"

# ── Step 4d: Trusted roots ──────────────────────────────────────────────
# Windows trusts the roots of Microsoft's Trusted Root Program, each for the
# usages Microsoft's root list gives it, and distrusts the certificates of
# its disallowed list. macOS trusts other roots, so a signature that Windows
# accepts can fail in Wine. fetch-trust-lists.pl downloads both lists as they
# are now, with the roots, checks Microsoft's signatures on them and writes
# them to share/wine/certs, which Wine's crypt32 imports into every prefix
# (sync_data_dir_certs). The lists change often, so they are fetched on every
# bundle and not pinned; the cache keeps the roots and lets a list that did
# not change be confirmed without downloading it. A list that cannot be
# downloaded or checked stops the bundle. share/wine/TRUST_LISTS records the
# sequence number of each list and when it took effect.
time_mark "Step 4d: Trusted roots"
echo "==> Step 4d: Trusted roots"
mkdir -p "$TMP_DIR/trust-lists"
TMPDIR="$TMP_DIR/trust-lists" perl "$REPO_DIR/bin/fetch-trust-lists.pl" "$CACHE_DIR" \
    "$WINE_DIR/share/wine/certs" "$WINE_DIR/share/wine/TRUST_LISTS"
TMPDIR="$TMP_DIR/trust-lists" perl "$REPO_DIR/bin/fetch-trust-lists.pl" --self-test "$CACHE_DIR" \
    "$WINE_DIR/share/wine/certs"

# ── Step 4e: Split off PE symbols ───────────────────────────────────────
# Wine, DXMT and FEX are built with DWARF debug info, and most PE files also
# carry a COFF symbol table. Together they make up more than half the size
# of the PE modules and only serve a debugger or the symbolizing of a crash
# report, so the bundle ships none of them. Every PE file under lib/wine is
# stripped of both here. With --symbols the unstripped copy of each stripped
# file goes to <dest>/wine-symbols (cleared in Step 0), next to the bundle,
# under the same relative path: an address in
# lib/wine/<arch>-windows/foo.dll is looked up in
# wine-symbols/lib/wine/<arch>-windows/foo.dll. The files are stripped in
# parallel batches (strip_pe), and errors are listed sorted by file once all
# are done. llvm-strip keeps the DOS stub, which holds Wine's builtin
# marker, and handles ARM64X images. It cannot read the symbol table GNU ld
# writes for some i386 DLLs; there the table and its strings, which end the
# file, are cut off instead (drop_coff_symtab). Step 5 checks that no PE
# file kept either. With --keep-symbols the stripping is skipped: the PE
# files keep their symbols, and Step 5 counts them instead of failing.
time_mark "Step 4e: Split off PE symbols"
echo "==> Step 4e: Split off PE symbols"
# mtld3d's DLLs as installed, for Step 5's comparison with the release.
if in_list mtld3d "$D3D9_IMPLS"; then
    for arch in i386-windows "$PE64_DIR"; do
        mkdir -p "$TMP_DIR/installed/$arch"
        cp -p "$d3d9tree/mtld3d/$arch/d3d9.dll" "$d3d9tree/mtld3d/$arch/mtld3d.dll" "$TMP_DIR/installed/$arch/"
    done
    if in_list mtld3d "$D3D8_IMPLS"; then
        cp -p "$d3d8tree/mtld3d/i386-windows/d3d8.dll" "$TMP_DIR/installed/i386-windows/"
    fi
fi
if [ "$KEEP_SYMBOLS" -eq 1 ]; then
    echo "    --keep-symbols: the PE files keep their DWARF and COFF symbols"
else
    # Every PE file, in parallel batches.
    STRIP_WORK="$TMP_DIR/strip"
    STRIP_ERRORS="$TMP_DIR/strip-errors"
    mkdir -p "$STRIP_WORK" "$STRIP_ERRORS"
    export WINE_DIR MINGW_DIR SYMBOLS_DIR WITH_SYMBOLS STRIP_WORK STRIP_ERRORS
    export -f strip_pe drop_coff_symtab coff_symtab
    # pipefail in a subshell, so a failing find or perl stops the step instead
    # of handing xargs an empty list.
    (
        set -o pipefail
        find "$WINE_DIR/lib/wine" -type f ! -name '*.a' -print0 | pe_scan | cut -f1 \
            | while IFS= read -r f; do
                  printf '%s\0' "${f#"$WINE_DIR"/}"
              done \
            | xargs -0 -n 32 -P "$(sysctl -n hw.ncpu)" /bin/bash -c 'strip_pe "$@"' _ > "$TMP_DIR/stripped.list"
    )
    if [ -n "$(ls "$STRIP_ERRORS")" ]; then
        for e in $(ls "$STRIP_ERRORS" | LC_ALL=C sort); do
            cat "$STRIP_ERRORS/$e"
        done
        exit 1
    fi
    split=$(wc -l < "$TMP_DIR/stripped.list" | tr -d ' ')
    if [ "$WITH_SYMBOLS" -eq 1 ]; then
        echo "    $split PE files stripped, their symbols in $SYMBOLS_DIR"
    else
        echo "    $split PE files stripped (--symbols keeps a copy with their symbols)"
    fi
fi

# DLSS in a game loads nvngx.dll from the NGXCore path DXMT's dxgi.dll
# registers, C:\windows\system32, and first checks its Authenticode signature
# with WinVerifyTrust, which rejects an unsigned file. The file there is the
# placeholder wineboot copies from the marker in the default dir, appended
# data included, so that marker is signed, and DXMT's nvngx.dll in the tree
# with it. sign-pe.pl signs them with a key it makes for this run and deletes
# before it exits, and writes the key's certificate to share/wine/certs.
# Wine's crypt32 syncs the certificates there into the prefix's trusted roots
# like the host's (sync_data_dir_certs), so the certificate of the build a
# prefix runs replaces that of the build before. This runs after the
# stripping, which would drop the signature, and before Step 4g seals wine.app.
# A copy of nvngx.dll that a second throwaway key signs, whose certificate
# goes nowhere, lets check_nvext_runs check that WinVerifyTrust rejects a
# signer the prefix does not trust. Mullion's nvngx.dll is signed with the
# same key.
NVNGX_TREES=()
for impl in dxgi/dxmt d3d12/mullion; do
    if in_list "${impl#*/}" "$DXGI_IMPLS $D3D12_IMPLS"; then
        NVNGX_TREES+=("$impl")
    fi
done
if [ "${#NVNGX_TREES[@]}" -gt 0 ]; then
    time_mark "Step 4e: Authenticode signatures"
    mkdir -p "$WINE_DIR/share/wine/certs"
    cp "$WINE_DIR/lib/wine/$PE64_DIR/nvngx.dll" "$TMP_DIR/nvngx-untrusted.dll"
    nvngx_signed=("$WINE_DIR/lib/wine/$PE64_DIR/nvngx.dll")
    for impl in "${NVNGX_TREES[@]}"; do
        nvngx_signed+=("$WINE_DIR/lib/wine/$impl/$PE64_DIR/nvngx.dll")
    done
    TMPDIR="$TMP_DIR" perl "$REPO_DIR/bin/sign-pe.pl" "$WINE_DIR/share/wine/certs/$SIGNING_CERT" \
        "${nvngx_signed[@]}"
    TMPDIR="$TMP_DIR" perl "$REPO_DIR/bin/sign-pe.pl" "$TMP_DIR/untrusted.cer" \
        "$TMP_DIR/nvngx-untrusted.dll"
    echo "    nvngx.dll signed, certificate in share/wine/certs/$SIGNING_CERT"
fi

# ── Step 4f: Remove inherited quarantine ──────────────────────────────
# Extracting and copying the checksum-verified downloads can preserve
# download quarantine, which blocks libraries such as winemetal.so at load time.
# Clear only that attribute from the assembled bundle before running it. Keep
# signatures and other metadata intact; -s acts on symlinks themselves so this
# cannot change a target outside the bundle.
time_mark "Step 4f: Remove inherited quarantine"
echo "==> Step 4f: Remove inherited quarantine"
if ! xattr -drs com.apple.quarantine "$WINE_DIR"; then
    echo "Error: failed to remove inherited quarantine from $WINE_DIR" >&2
    exit 1
fi

# ── Step 4g: Loader app ─────────────────────────────────────────────────
# Signs every Mach-O file of the bundle and seals wine.app, which holds the
# whole tree (package_loader). Last of all that writes into the tree, so
# nothing changes the bundle after it is sealed; Step 5 and the smoke test
# only read it, and Step 6 checks that the seal still holds. A .DS_Store
# that a Finder window wrote into the tree goes first: sealed, it would
# break the seal when Step 6 removes it.
time_mark "Step 4g: Loader app"
echo "==> Step 4g: Loader app"
remove_ds_store "$WINE_DIR"
package_loader

# ── Step 5: Verify ──────────────────────────────────────────────────────
time_mark "Step 5: library references"
echo "==> Step 5: Verify"

echo "  wine binary: $(file -L "$WINE_DIR/bin/wine" | sed 's|.*/||')"

# Check that no bundled dylib or .so module still loads from a prefix outside
# the bundle, the side-tree unix libs included (symlinks resolve to the real
# modules in the default unix dir, so this also proves the side-tree links
# are intact).
LEAKED=0
check_no_leaks "$EXT_DIR"/*.dylib "$EXT_DIR"/gstreamer-1.0/*.dylib
check_no_leaks "$unixdir"/*.so \
               "$WINE_DIR"/lib/wine/{dxgi,d3d12}/*/"$UNIX_DIR"/*.so \
               "$WINE_DIR"/lib/wine/d3d9/*/"$UNIX_DIR"/*.so \
               "$APP_DIR/Contents/MacOS/wine" "$APP_DIR"/Contents/Frameworks/*.dylib
check_rpath_deps "$EXT_DIR"/*.dylib "$EXT_DIR"/gstreamer-1.0/*.dylib
if [ $LEAKED -ne 0 ]; then
    echo "Error: bundle is not self-contained"
    exit 1
fi
echo "  All binaries clean, no ${LEAK_PREFIXES// / or } references, no @rpath dependency outside the bundle."
# With nothing left that points outside the bundle, a library that loads
# has found every dependency inside it.
check_dylibs_load "$EXT_DIR"/*.dylib "$EXT_DIR"/gstreamer-1.0/*.dylib
echo "  Every dylib in lib/external and lib/external/gstreamer-1.0 loads."
check_gstreamer

# The Direct3D backends and everything else copied in rather than built,
# which nothing the build does would have caught.
time_mark "Step 5: copied-in components"
WANT=("lib/wine/$UNIX_DIR/compatdb.so"
      "lib/wine/$PE64_DIR/dxgi.dll" "lib/wine/i386-windows/dxgi.dll"
      "lib/wine/$PE64_DIR/d3d9.dll" "lib/wine/i386-windows/d3d9.dll"
      "lib/wine/$PE64_DIR/xtajit.dll" "lib/wine/$PE64_DIR/xtajit64.dll"
      "lib/wine/$PE64_DIR/libwow64fex.dll" "lib/wine/$PE64_DIR/libarm64ecfex.dll"
      "lib/wine/$UNIX_DIR/libwow64fex.so" "lib/wine/$UNIX_DIR/libarm64ecfex.so"
      "lib/external/libvulkan.1.dylib" "lib/external/libvulkan_kosmickrisp.dylib"
      "lib/external/libEGL.1.dylib" "lib/external/$MESA_GALLIUM"
      "share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json"
      "lib/external/$GFXR_LAYER" "share/vulkan/explicit_layer.d/$GFXR_MANIFEST"
      "share/licenses/gfxreconstruct.txt" "share/licenses/gfxreconstruct-third-party.txt"
      "lib/wine/$UNIX_DIR/winevulkan.so"
      "lib/wine/$PE64_DIR/vulkan-1.dll" "lib/wine/$PE64_DIR/winevulkan.dll"
      "lib/wine/i386-windows/vulkan-1.dll" "lib/wine/i386-windows/winevulkan.dll"
      "lib/wine/$UNIX_DIR/winegstreamer.so"
      "lib/wine/$PE64_DIR/winegstreamer.dll" "lib/wine/i386-windows/winegstreamer.dll"
      "lib/external/$GST_LIBGSTREAMER" "lib/external/gstreamer-1.0"
      "$ICON_FONT" "$ICON_FONT_LICENSE"
      "$WINE_MONO_DIR/bin/libmono-2.0-x86.dll" "$WINE_MONO_DIR/bin/libmono-2.0-x86_64.dll"
      "$WINE_MONO_DIR/bin/libmono-2.0-arm64.dll" "$WINE_MONO_DIR/support/winemono-support.msi"
      "$WINE_MONO_LICENSE"
      "wine.app/Contents/MacOS/wine"
      "wine.app/Contents/Frameworks/winerealloc.dylib"
      "wine.app/Contents/Info.plist"
      "wine.app/Contents/embedded.provisionprofile"
      "share/wine/certs/authroot.p7c" "share/wine/certs/authroot.stl"
      "share/wine/certs/disallowedcert.stl" "share/wine/TRUST_LISTS"
      "${LICENSE_WANT[@]}")
# Wine builds winscard only when configure finds PCSC (build-wine.sh);
# check_no_leaks above holds winscard.so to the system's framework.
WANT+=("lib/wine/$UNIX_DIR/winscard.so"
       "lib/wine/$PE64_DIR/winscard.dll" "lib/wine/i386-windows/winscard.dll")
if in_list dxmt "$DXGI_IMPLS"; then
    WANT+=("lib/wine/$UNIX_DIR/winemetal.so"
           "lib/wine/dxgi/dxmt/$PE64_DIR/dxgi.dll"
           "lib/wine/dxgi/dxmt/$PE64_DIR/winemetal.dll"
           "lib/wine/dxgi/dxmt/$PE64_DIR/nvngx.dll"
           "lib/wine/dxgi/dxmt/$PE64_DIR/nvapi64.dll"
           "share/wine/certs/$SIGNING_CERT"
           "lib/wine/dxgi/dxmt/$UNIX_DIR/winemetal.so"
           "lib/wine/dxgi/dxmt/i386-windows/dxgi.dll"
           "lib/wine/dxgi/dxmt/i386-windows/winemetal.dll"
           "lib/wine/dxgi/dxmt/$PE64_DIR/d3d12.dll"
           "lib/wine/dxgi/dxmt/$PE64_DIR/d3d12core.dll")
fi
if in_list mullion "$D3D12_IMPLS"; then
    for f in $MULLION_FILES; do
        WANT+=("lib/wine/d3d12/mullion/$f")
    done
fi
if in_list wined3d "$DXGI_IMPLS"; then
    WANT+=("lib/wine/dxgi/wined3d/$PE64_DIR/dxgi.dll"
           "lib/wine/dxgi/wined3d/$PE64_DIR/d3d10_1.dll"
           "lib/wine/dxgi/wined3d/i386-windows/dxgi.dll"
           "lib/wine/dxgi/wined3d/i386-windows/d3d10_1.dll")
fi
if in_list mtld3d "$D3D9_IMPLS"; then
    WANT+=("lib/wine/d3d9/mtld3d/$UNIX_DIR/mtld3d.so"
           "lib/wine/d3d9/mtld3d/i386-windows/mtld3d.dll"
           "lib/wine/d3d9/mtld3d/$PE64_DIR/mtld3d.dll")
fi
if in_list wined3d "$D3D9_IMPLS"; then
    WANT+=("lib/wine/d3d9/wined3d/i386-windows/d3d9.dll"
           "lib/wine/d3d9/wined3d/$PE64_DIR/d3d9.dll")
fi
if in_list mtld3d "$D3D8_IMPLS"; then
    WANT+=("lib/wine/d3d8/mtld3d/i386-windows/d3d8.dll")
fi
if in_list wined3d "$D3D8_IMPLS"; then
    WANT+=("lib/wine/d3d8/wined3d/i386-windows/d3d8.dll")
fi
if [ "$RUNTIME_ONLY" -eq 0 ]; then
    WANT+=("lib/wine/x86_64-windows/libwinecrt0.a" "lib/wine/x86_64-windows/libntdll.a")
    for pe in $WINE_TEST_PE_DIRS; do
        for t in $(wine_tests "$pe"); do
            WANT+=("lib/wine/tests/$pe/${t}_test.exe")
        done
    done
    WANT+=("lib/wine/tests/VERSION" "lib/wine/tests/COMPONENTS")
fi
MISSING=0
for want in "${WANT[@]}"; do
    # -e follows symlinks, so this also proves the tree .so links resolve.
    if [ ! -e "$WINE_DIR/$want" ]; then
        echo "  ERROR: missing $want"
        MISSING=1
    fi
done
# D3D12 is 64-bit only: no i386 d3d12.dll or d3d12core.dll in the default
# dir (Step 3b) or in any Direct3D tree (lib/wine/<family>/<impl>), so a
# 32-bit process gets 126 loading it whichever trees compatdb.so prepends,
# which the smoke test's i686 runs check (check_d3d12_runs).
for f in "$WINE_DIR"/lib/wine/i386-windows/d3d12.dll "$WINE_DIR"/lib/wine/i386-windows/d3d12core.dll \
         "$WINE_DIR"/lib/wine/*/*/i386-windows/d3d12.dll "$WINE_DIR"/lib/wine/*/*/i386-windows/d3d12core.dll; do
    if [ -e "$f" ]; then
        echo "  ERROR: ${f#"$WINE_DIR/"} is installed, though D3D12 is 64-bit only"
        MISSING=1
    fi
done
# The icon font serves only the names wine.inf aliases to its family.
for name in "Segoe MDL2 Assets" "Segoe Fluent Icons"; do
    if ! grep -qF "HKCU,Software\\Wine\\Fonts\\Replacements,\"$name\",,\"Symbols\"" "$WINE_DIR/share/wine/wine.inf"; then
        echo "  ERROR: wine.inf does not alias $name to the icon font"
        MISSING=1
    fi
done
# A d3d9.dll or d3d8.dll named like mtld3d's could still be Wine's or the
# tarball's unmarked one in native/, and an mtld3d.dll its placeholder in
# prefix-markers/; only a byte comparison proves the right copy landed in
# the tree. Step 4e kept a copy of each as it was installed, before
# stripping.
if in_list mtld3d "$D3D9_IMPLS"; then
    for arch in i386-windows "$PE64_DIR"; do
        for dll in d3d9 mtld3d; do
            if ! cmp -s "$MTLD3D_SRC/$arch/$dll.dll" "$TMP_DIR/installed/$arch/$dll.dll"; then
                echo "  ERROR: d3d9/mtld3d/$arch/$dll.dll is not the release's $arch/$dll.dll"
                MISSING=1
            fi
        done
    done
    if in_list mtld3d "$D3D8_IMPLS" \
        && ! cmp -s "$MTLD3D_SRC/i386-windows/d3d8.dll" "$TMP_DIR/installed/i386-windows/d3d8.dll"; then
        echo "  ERROR: d3d8/mtld3d/i386-windows/d3d8.dll is not the release's i386-windows/d3d8.dll"
        MISSING=1
    fi
fi
# Mullion's part is its D3D12: the tree has no file MULLION_FILES does not
# name, so none of Mullion's own D3D10, D3D11 and DXGI, which would come
# before DXMT's, and none for i386. Its mullionmetal.so has the rpath that
# finds winemac.so and ntdll.so from the tree.
if in_list mullion "$D3D12_IMPLS"; then
    while IFS= read -r f; do
        if ! in_list "$f" "$(echo $MULLION_FILES)"; then
            echo "  ERROR: d3d12/mullion/$f is not a part of Mullion's D3D12"
            MISSING=1
        fi
    done < <(cd "$WINE_DIR/lib/wine/d3d12/mullion" && find . ! -type d | sed 's|^\./||')
    f="$WINE_DIR/lib/wine/d3d12/mullion/$UNIX_DIR/mullionmetal.so"
    if ! otool -l "$f" | grep -qE " +path @loader_path/\.\./\.\./\.\./$UNIX_DIR \(offset"; then
        echo "  ERROR: d3d12/mullion/$UNIX_DIR/mullionmetal.so has no rpath to the default unix dir"
        MISSING=1
    fi
fi
# The emulator Wine loads by default has to be FEX, not the stub it replaced.
for pair in libwow64fex:xtajit libarm64ecfex:xtajit64; do
    if ! cmp -s "$WINE_DIR/lib/wine/$PE64_DIR/${pair%%:*}.dll" \
                "$WINE_DIR/lib/wine/$PE64_DIR/${pair##*:}.dll"; then
        echo "  ERROR: $PE64_DIR/${pair##*:}.dll is not FEX's ${pair%%:*}.dll"
        MISSING=1
    fi
done
# The tests' VERSION has to name the Wine this bundle runs, since both come
# from one build: its first line is what bin/wine --version prints.
if [ "$RUNTIME_ONLY" -eq 0 ] && [ -f "$WINE_DIR/lib/wine/tests/VERSION" ]; then
    tests_version=$(head -n 1 "$WINE_DIR/lib/wine/tests/VERSION")
    if ! wine_version=$("$WINE_DIR/bin/wine" --version) || [ -z "$wine_version" ]; then
        echo "  ERROR: bin/wine --version failed"
        MISSING=1
    elif [ "$tests_version" != "$wine_version" ]; then
        echo "  ERROR: lib/wine/tests/VERSION says $tests_version, but bin/wine --version prints $wine_version (run build-wine.sh)"
        MISSING=1
    fi
fi
if [ "$RUNTIME_ONLY" -eq 0 ] && [ -f "$WINE_DIR/lib/wine/tests/COMPONENTS" ]; then
    check_test_components "$WINE_DIR/lib/wine/tests/COMPONENTS"
fi
if [ $MISSING -ne 0 ]; then
    echo "Error: copied-in components are not installed correctly"
    exit 1
fi
echo "  Direct3D trees (dxgi: $DXGI_IMPLS; d3d12: $D3D12_IMPLS; d3d9: $D3D9_IMPLS; d3d8: $D3D8_IMPLS) and the other copied-in components in place."

# Every name a Direct3D tree supplies has a marker in the default dir, with
# the machine Step 4 gives it: i386 in i386-windows, and a hybrid one (ARM64
# with ARM64EC metadata, which pe_is_arm64x tells) in the 64-bit dir. A
# marker of the wrong machine, which would keep one kind of process from the
# name, fails the step.
time_mark "Step 5: marker machines"
BADMARK=0
for family in dxgi d3d12 d3d9 d3d8; do
    for arch in i386-windows "$PE64_DIR"; do
        for dll in $(family_dlls "$family" "$arch"); do
            f="$WINE_DIR/lib/wine/$arch/$dll.dll"
            if [ ! -f "$f" ] || ! head -c 128 "$f" | grep -qa "Wine placeholder DLL"; then
                echo "  ERROR: $arch/$dll.dll is not a fake-module marker"
                BADMARK=1
            elif [ "$arch" = i386-windows ]; then
                if [ "$(pe_machine "$f")" != 014c ]; then
                    echo "  ERROR: the marker $arch/$dll.dll has the PE machine $(pe_machine "$f"), not 014c"
                    BADMARK=1
                fi
            elif ! pe_is_arm64x "$f"; then
                echo "  ERROR: the marker $arch/$dll.dll is not a hybrid one (PE machine $(pe_machine "$f"))"
                BADMARK=1
            fi
        done
    done
done
if [ $BADMARK -ne 0 ]; then
    echo "Error: the Direct3D markers in the default dirs do not have the machines Step 4 gives them"
    exit 1
fi
HYBRID_MARKERS=$(for family in dxgi d3d12 d3d9; do family_dlls "$family" "$PE64_DIR"; done | sort -u | tr '\n' ' ')
echo "  Direct3D markers in place, hybrid in $PE64_DIR: ${HYBRID_MARKERS% }"

# An x64 process runs as ARM64EC and looks up its 64-bit modules in the
# PE64_DIR directories, the default one and every Direct3D tree's, so
# everything there that it can load has to run natively, and x86_64 code
# (which it would run under FEX) or plain ARM64 code (which it cannot load
# at all) must not land there by accident: check_pe64_native in profile.sh
# has the rule and what it lets through.
time_mark "Step 5: native 64-bit PE"
if ! check_pe64_native "$WINE_DIR"; then
    echo "Error: the $PE64_DIR dirs hold PE files that an x64 process would not run natively"
    exit 1
fi

# Step 4e stripped every PE file's symbols; none may be left, except with
# --keep-symbols, which reports how many files carry them. One header scan
# (pe_scan) finds the PE files and their COFF symbol tables, and llvm-objdump
# reads their section tables in parallel batches (pe_debug_files). The scan
# walks the tree in wine.app, where every file of the bundle but the app's
# own lies, and names each file by its path in the tree.
time_mark "Step 5: PE symbol check"
(
    set -o pipefail
    find "$TREE_DIR" -type f ! -name '*.a' -print0 | pe_scan > "$TMP_DIR/pe-scan"
)
# A scan that came back empty, or without a module every bundle has, read
# nothing and would pass for a clean bundle.
if ! cut -f1 "$TMP_DIR/pe-scan" | grep -xF "$TREE_DIR/lib/wine/$PE64_DIR/ntdll.dll" >/dev/null; then
    echo "  ERROR: the PE scan found $(wc -l < "$TMP_DIR/pe-scan" | tr -d ' ') files, not lib/wine/$PE64_DIR/ntdll.dll"
    exit 1
fi
: > "$TMP_DIR/pe-check"
: > "$TMP_DIR/pe-symboled"
while IFS=$'\t' read -r f ptr count; do
    rel="${f#"$TREE_DIR"/}"
    printf '%s\0' "$f" >> "$TMP_DIR/pe-check"
    if [ "$ptr" != 0 ] || [ "$count" != 0 ]; then
        echo "$rel" >> "$TMP_DIR/pe-symboled"
    fi
done < "$TMP_DIR/pe-scan"
export MINGW_DIR
export -f pe_debug_files
xargs -0 -n 64 -P "$(sysctl -n hw.ncpu)" /bin/bash -c 'pe_debug_files "$@"' _ \
    < "$TMP_DIR/pe-check" > "$TMP_DIR/pe-debug"
unreadable=$(grep '^!' "$TMP_DIR/pe-debug" | LC_ALL=C sort | head -1)
if [ -n "$unreadable" ]; then
    echo "  ERROR: llvm-objdump cannot read ${unreadable#!"$TREE_DIR"/}:"
    "$MINGW_DIR/bin/llvm-objdump" -h "${unreadable#!}" 2>&1 || true
    exit 1
fi
while IFS= read -r f; do
    echo "${f#"$TREE_DIR"/}" >> "$TMP_DIR/pe-symboled"
done < "$TMP_DIR/pe-debug"
if [ "$KEEP_SYMBOLS" -eq 1 ]; then
    symboled=$(LC_ALL=C sort -u "$TMP_DIR/pe-symboled" | wc -l | tr -d ' ')
    echo "  --keep-symbols: $symboled PE files carry debug sections or a symbol table."
elif [ -s "$TMP_DIR/pe-symboled" ]; then
    echo "  ERROR: PE files with debug sections or a symbol table:"
    LC_ALL=C sort -u "$TMP_DIR/pe-symboled" | sed 's/^/    /'
    exit 1
else
    echo "  No PE file carries debug sections or a symbol table."
fi

# A symlink whose target a step removed or never installed fails only at run
# time, or, inside wine.app, as a signature that does not verify.
time_mark "Step 5: dangling symlinks"
DANGLING=$(find "$WINE_DIR" -type l ! -exec test -e {} \; -print)
if [ -n "$DANGLING" ]; then
    echo "  ERROR: dangling symlinks:"
    echo "$DANGLING" | sed "s|^$WINE_DIR/|    |"
    exit 1
fi
echo "  No dangling symlinks."

time_mark "Step 5: Vulkan, EGL, compatdb hooks and loader signature"
check_vulkan
check_capture_layer
check_egl
check_compat_hooks
check_loader_app

# After everything above is in place, so the copied-in components and
# compatdb.so are checked as well as what Wine built.
time_mark "Step 5: minos"
echo "  Checking every Mach-O against macOS $MACOS_FLOOR..."
check_minos "$WINE_DIR"
if [ -n "$FLOOR_NEWER_FUNCS" ]; then
    check_floor_newer_imports
fi
check_host_symbols

if [ "$SKIP_SMOKE" -eq 1 ]; then
    echo "  Smoke test skipped (--skip-smoke)."
else
    smoke_test
fi

# The full bundle loses its .DS_Store files, with or without a runtime-only
# copy, and its wine.app has to verify still: a write into the tree after
# Step 4g, by a step or a program the smoke test ran, would break the seal.
remove_ds_store "$WINE_DIR"
if ! codesign --verify --deep --strict "$APP_DIR" 2>"$TMP_DIR/codesign.log"; then
    echo "Error: wine.app no longer verifies after Step 5 and the smoke test:"
    cat "$TMP_DIR/codesign.log"
    exit 1
fi
echo "  wine.app still verifies."

# ── Step 6: Runtime-only copy ───────────────────────────────────────────
# With --runtime-dest, the runtime-only bundle from the full one, after the
# smoke test, so that a bundle that fails it is not copied.
if [ -n "$RUNTIME_DEST" ]; then
    time_mark "Step 6: Runtime-only copy"
    echo "==> Step 6: Runtime-only copy"
    copy_runtime
fi

echo ""
print_timings
echo "==> Done! Distribution is at:"
echo "    $DIST_DIR/wine/"
if [ "$RUNTIME_ONLY" -eq 1 ]; then
    echo "    (runtime only, no development files)"
fi
if [ -n "$RUNTIME_DEST" ]; then
    echo "    $RUNTIME_WINE_DIR/"
    echo "    (runtime only, no development files)"
fi
