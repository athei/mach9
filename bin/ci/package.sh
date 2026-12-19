#!/bin/bash
set -e

# package.sh [--notes-only] <tag> <outdir> <runtime-dir>: pack the bundles
# bundle-wine.sh made, the full one in its place in the layout (BUNDLE_DEST
# in profile.sh) and the runtime-only copy its --runtime-dest wrote to
# <runtime-dir>/wine, as the release <tag>, into <outdir>:
#
#   wine-<tag>-macos-arm64.tar.xz          the runtime-only bundle, as wine/:
#                                          the engine a launcher embeds, with
#                                          the wine.app Mach9.app carries
#   wine-<tag>-macos-arm64-dev.tar.xz      the full bundle, as wine/: the
#                                          headers, link libraries and tests
#                                          besides, in a wine.app of its own
#   wine-<tag>-macos-arm64-symbols.tar.xz  wine-symbols/ (bundle-wine.sh
#                                          --symbols), without its tree marker
#   notes.md                               the components section of the
#                                          release notes (release.yml)
#   sources.txt                            the same sources with full
#                                          commits, an asset of the release
#                                          that tag-forks.sh tags the forks
#                                          from
#
# Both bundles hold wine.app with the tree inside it and the links into it at
# their root (bundle-wine.sh, Step 2b). A release packs them after it
# stapled the notarization ticket to each wine.app (release.yml); the
# ticket and the seal are files inside wine.app, which the archives keep.
# Each wine.app has to verify, and without --notes-only carry its ticket,
# before anything is packed (check_bundle_app).
#
# The bundles are compressed at xz's default preset, since they are what
# people download. The symbols, much larger, take a faster preset, which
# compresses them several times as fast for a somewhat larger archive.
# All go through xz's own command, which has to be on PATH (Homebrew's xz).
#
# The notes are one bullet per source the bundle was built from: the Wine
# source, as the ref in pins/wine-src.ref with the commit and `git describe`
# of WINE_SRC, this repository's commit, and the ref and commit of each of
# GIT_SOURCES (bin/lib/sources.sh): FEX, Mesa, DXMT, vkd3d-proton and
# Mullion, whose refs are branches, and GStreamer and its FFmpeg, which
# redist.env pins. The
# rest is pinned by this repository's commit, except the Homebrew libraries
# in lib/external, which the notes do not name (the bundle's source notice
# names those under a GNU licence). The Wine source and this
# repository must have no uncommitted changes, and the Wine SDK must be
# staged from that Wine commit, or the notes would name something the bundle
# was not built from.
#
# sources.txt has one line per source of the notes, as
# "<name> <repository URL> <commit>" with the full commit, which the notes
# abbreviate: every git source the source notice names, and FEX and Mesa,
# which ship under the MIT licence and are not in it. The repository is the
# public one, as the notice finds it (published_repo), and the script fails
# on a line bin/tag-forks.sh would refuse (sources_line_ok). The tag run
# attaches the file to the draft, so the commits a release was built from in
# CI can still be read after the fork branches were rebased.
#
# --notes-only runs every check that comes before packing and writes and
# prints the notes, but packs only a small part of each of the three trees
# into a temporary directory, which it lists with macOS's tar and deletes
# (trial_pack). A run that publishes nothing (release.yml on main or on a
# pull request) still fails where a release would, and runs the same
# packing code, without spending the time to pack the whole trees.

SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
# BUNDLE_DEST, WINE_SRC, WINE_SDK_DIR, FEX_DIST, MESA_DIST, GSTREAMER_DIST,
# DXMT_DIST, VKD3D_PROTON_DIST, MULLION_DIST, the repositories with their
# refs, and
# wine_src_commit.
# shellcheck source=../lib/profile.sh
. "$SCRIPT_DIR/lib/profile.sh"
# GStreamer's tag and repository.
# shellcheck source=../../pins/redist.env
. "$PINS_DIR/redist.env"
# GIT_SOURCES, github_name, published_repo, source_commit, mach9_repo and
# sources_line_ok.
# shellcheck source=../lib/sources.sh
. "$SCRIPT_DIR/lib/sources.sh"

usage() {
    echo "Usage: $0 [--notes-only] <tag> <outdir> <runtime-dir>"
    exit 1
}

NOTES_ONLY=0
if [ "${1:-}" = --notes-only ]; then
    NOTES_ONLY=1
    shift
fi
[ $# -eq 3 ] || usage
case "$1" in
    -*) usage ;;
esac
TAG="$1"
OUT="$2"
RUNTIME_DIR="$3"
WINE_DIR="$BUNDLE_DEST/wine"
RUNTIME_WINE_DIR="$RUNTIME_DIR/wine"
SYMBOLS_DIR="$BUNDLE_DEST/wine-symbols"
BUNDLE_TAR="$OUT/wine-$TAG-macos-arm64.tar.xz"
DEV_TAR="$OUT/wine-$TAG-macos-arm64-dev.tar.xz"
SYMBOLS_TAR="$OUT/wine-$TAG-macos-arm64-symbols.tar.xz"
NOTES="$OUT/notes.md"
SOURCES="$OUT/sources.txt"

# short <commit>: the commit abbreviated as the release notes write it.
short() {
    echo "${1:0:11}"
}

# clean_tree <dir>: exit unless the git checkout <dir> has no uncommitted
# changes to tracked files.
clean_tree() {
    if [ -n "$(git -C "$1" status --porcelain --untracked-files=no)" ]; then
        echo "Error: $1 has uncommitted changes, so the notes cannot name what was built"
        git -C "$1" status --short --untracked-files=no
        exit 1
    fi
}

# pack <out> <dir> <preset> [<tar option>...] -- <name>...: write the paths
# <name> in <dir> to <out> as a tar compressed by xz at <preset>, with every
# core. Symlinks are packed as symlinks, so the links at the root of a bundle
# stay links into its wine.app. Extended attributes, ACLs, file flags and
# AppleDouble files are left out, so nothing the build host attached
# (quarantine, provenance) travels with the bundle. Code signatures, the
# seal of wine.app and its stapled ticket are files, inside the Mach-O
# files and wine.app/Contents, not attributes. The compression is xz's own
# command and not tar's -J, because macOS's tar compresses on one thread
# whatever its xz:threads option says. A failure of either half removes
# <out>.
pack() {
    local out="$1" dir="$2" preset="$3" opts=()
    shift 3
    while [ "$1" != -- ]; do
        opts+=("$1")
        shift
    done
    shift
    echo "    $(basename "$out") (xz -$preset)"
    rm -f "$out"
    (
        set -o pipefail
        COPYFILE_DISABLE=1 tar --no-xattrs --no-acls --no-fflags --no-mac-metadata \
            ${opts[@]+"${opts[@]}"} -C "$dir" -cf - "$@" | xz -T0 "-$preset" > "$out"
    ) || {
        rm -f "$out"
        echo "Error: packing $* of $dir into $out failed"
        exit 1
    }
}

# check_bundle_app <dir> <what>: exit unless the bundle <what> in
# <dir>/wine passes these, before anything is packed:
#   - its root holds only wine.app and the links into its tree
#     (check_bundle_root in profile.sh), so nothing outside the seal, such
#     as a notarization log, is packed;
#   - wine.app verifies with every file sealed in it, so an archive never
#     ships a tree its seal does not match;
#   - unless --notes-only, wine.app carries a stapled ticket, so a release
#     never ships a bundle that needs Apple's servers on its first start.
check_bundle_app() {
    local log
    if [ ! -d "$1/wine/wine.app" ]; then
        echo "Error: no wine.app in $1/wine ($2; run bundle-wine.sh)"
        exit 1
    fi
    check_bundle_root "$1/wine"
    if ! log=$(codesign --verify --deep --strict "$1/wine/wine.app" 2>&1); then
        echo "Error: $1/wine/wine.app ($2) does not verify:"
        echo "$log"
        exit 1
    fi
    if [ "$NOTES_ONLY" -eq 0 ] && ! log=$(xcrun stapler validate "$1/wine/wine.app" 2>&1); then
        echo "Error: $1/wine/wine.app ($2) carries no valid stapled ticket (release.yml staples it):"
        echo "$log"
        exit 1
    fi
}

# The file of wine-symbols that trial_pack packs: a small Wine module, which
# Wine builds with debug info, so Step 4e of bundle-wine.sh keeps a copy of
# it in every bundle made with --symbols.
TRIAL_SYMBOLS_FILE=lib/wine/i386-windows/version.dll

# trial_list <archive>: print what macOS's tar lists in <archive>, or exit.
trial_list() {
    /usr/bin/tar -tJf "$1" || {
        echo "Error: /usr/bin/tar cannot list $1" >&2
        exit 1
    }
}

# The part of a bundle that trial_pack packs: the link bin at its root and
# the seal of its wine.app, which a release packs as they are.
TRIAL_BUNDLE_PATHS=(wine/bin wine/wine.app/Contents/_CodeSignature)

# trial_bundle <dir> <archive>: pack TRIAL_BUNDLE_PATHS of the bundle in
# <dir> into <archive> with pack(), list it with macOS's tar and exit unless
# it holds wine/bin as the link to the tree in wine.app and the seal.
trial_bundle() {
    local list
    pack "$2" "$1" 6 -- "${TRIAL_BUNDLE_PATHS[@]}"
    list=$(/usr/bin/tar -tvJf "$2") || {
        echo "Error: /usr/bin/tar cannot list $2"
        exit 1
    }
    echo "    ${2##*/} lists $(grep -c . <<< "$list") entries"
    if ! grep -q '^l.* wine/bin -> wine\.app/Contents/SharedSupport/wine/bin$' <<< "$list"; then
        echo "Error: ${2##*/} does not hold wine/bin as a link into wine.app:"
        echo "$list"
        exit 1
    fi
    if ! grep -q ' wine/wine\.app/Contents/_CodeSignature/CodeResources$' <<< "$list"; then
        echo "Error: ${2##*/} does not hold wine.app's seal"
        exit 1
    fi
}

# trial_pack: for --notes-only, pack a small part of each tree with pack(),
# as a release packs the whole of them, into a temporary directory, list
# each archive with macOS's tar and delete the directory. The bundles' part
# is TRIAL_BUNDLE_PATHS (trial_bundle). The symbols' part is a wine-symbols/
# in the temporary directory with TRIAL_SYMBOLS_FILE and the tree marker
# copied from the real one, packed with the options a release passes, so
# --exclude has to drop the marker.
TRIAL_DIR=""
trial_pack() {
    local in symbols_list
    if [ ! -f "$SYMBOLS_DIR/$TRIAL_SYMBOLS_FILE" ] || [ ! -f "$SYMBOLS_DIR/$TREE_MARKER" ]; then
        echo "Error: $SYMBOLS_DIR has no $TRIAL_SYMBOLS_FILE or no $TREE_MARKER"
        echo "to try packing with (run bundle-wine.sh with --symbols)"
        exit 1
    fi
    TRIAL_DIR=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/package-trial.XXXXXX")
    trap 'rm -rf "$TRIAL_DIR"' EXIT
    in="$TRIAL_DIR/in/wine-symbols"
    mkdir -p "$in/$(dirname "$TRIAL_SYMBOLS_FILE")"
    cp -p "$SYMBOLS_DIR/$TREE_MARKER" "$in/"
    cp -p "$SYMBOLS_DIR/$TRIAL_SYMBOLS_FILE" "$in/$TRIAL_SYMBOLS_FILE"
    trial_bundle "$RUNTIME_DIR" "$TRIAL_DIR/runtime.tar.xz"
    trial_bundle "$BUNDLE_DEST" "$TRIAL_DIR/dev.tar.xz"
    pack "$TRIAL_DIR/symbols.tar.xz" "$TRIAL_DIR/in" 3 --exclude "$TREE_MARKER" -- wine-symbols
    symbols_list=$(trial_list "$TRIAL_DIR/symbols.tar.xz")
    echo "    symbols.tar.xz lists $(grep -c . <<< "$symbols_list") entries"
    if ! grep -qxF "wine-symbols/$TRIAL_SYMBOLS_FILE" <<< "$symbols_list"; then
        echo "Error: symbols.tar.xz does not hold wine-symbols/$TRIAL_SYMBOLS_FILE"
        exit 1
    fi
    if grep -qF "$TREE_MARKER" <<< "$symbols_list"; then
        echo "Error: symbols.tar.xz holds $TREE_MARKER"
        exit 1
    fi
    rm -rf "$TRIAL_DIR"
}

if [ ! -L "$WINE_DIR/bin/wine" ] && [ ! -e "$WINE_DIR/bin/wine" ]; then
    echo "Error: no bundle at $WINE_DIR (run bundle-wine.sh)"
    exit 1
fi
if [ ! -L "$RUNTIME_WINE_DIR/bin/wine" ] && [ ! -e "$RUNTIME_WINE_DIR/bin/wine" ]; then
    echo "Error: no bundle at $RUNTIME_WINE_DIR (run bundle-wine.sh with --runtime-dest $RUNTIME_DIR)"
    exit 1
fi
# The full bundle has the headers and the runtime-only one has not, which
# tells the two apart if the arguments name the wrong one.
if [ ! -d "$WINE_DIR/include" ] || [ -e "$RUNTIME_WINE_DIR/include" ] || [ -L "$RUNTIME_WINE_DIR/include" ]; then
    echo "Error: $WINE_DIR is not a full bundle or $RUNTIME_WINE_DIR is not a runtime-only one"
    exit 1
fi
check_bundle_app "$RUNTIME_DIR" "runtime-only"
check_bundle_app "$BUNDLE_DEST" "full"
clean_tree "$REPO_DIR"
self="$(github_name "$(mach9_repo)")@$(git -C "$REPO_DIR" rev-parse --short=11 HEAD)"
if [ ! -d "$SYMBOLS_DIR" ]; then
    echo "Error: no $SYMBOLS_DIR (run bundle-wine.sh with --symbols)"
    exit 1
fi
clean_tree "$WINE_SRC"
wine_commit=$(wine_src_commit)
if [ "$(cat "$WINE_SDK_DIR/WINE_COMMIT" 2>/dev/null)" != "$wine_commit" ]; then
    echo "Error: the Wine SDK at $WINE_SDK_DIR is not for $WINE_SRC at $wine_commit,"
    echo "so the bundle may not be either (run build-wine.sh and bundle-wine.sh)"
    exit 1
fi
# The describe form the notes use: the release tag and the number of
# commits on top of it, without the commit, which they name already.
describe=$(git -C "$WINE_SRC" describe --long HEAD 2>/dev/null) || {
    echo "Error: git describe finds no Wine release tag in $WINE_SRC; fetch the tag"
    echo "of the release the source is based on"
    exit 1
}
describe=${describe%-g*}
wine_ref=$(tr -d '[:space:]' < "$PINS_DIR/wine-src.ref")
wine_repo=$(github_name "$(git -C "$WINE_SRC" remote get-url origin)")
while IFS=: read -r name _ _ file _; do
    if [ -z "$(source_commit "$file")" ]; then
        echo "Error: no commit of $name in $file (run build-wine.sh)"
        exit 1
    fi
done <<< "$GIT_SOURCES"
if ! command -v xz >/dev/null; then
    echo "Error: no xz on PATH (brew install xz)"
    exit 1
fi
mkdir -p "$OUT"

if [ "$NOTES_ONLY" -eq 1 ]; then
    echo "==> Packing a part of each tree to try it (--notes-only)"
    trial_pack
else
    echo "==> Packing $RUNTIME_WINE_DIR, $WINE_DIR and $SYMBOLS_DIR as $TAG"
    pack "$BUNDLE_TAR" "$RUNTIME_DIR" 6 -- wine
    pack "$DEV_TAR" "$BUNDLE_DEST" 6 -- wine
    pack "$SYMBOLS_TAR" "$BUNDLE_DEST" 3 --exclude "$TREE_MARKER" -- wine-symbols
fi
{
    echo "- Wine: $wine_repo@$wine_ref ($(short "$wine_commit"), $describe)"
    echo "- Mach9: $self"
    while IFS=: read -r name repo ref file _; do
        echo "- $name: $(github_name "${!repo}")@${!ref} ($(short "$(source_commit "$file")"))"
    done <<< "$GIT_SOURCES"
} > "$NOTES"
# source_line <name> <repository> <commit>: print the line of sources.txt for
# a source. When published_repo finds no public repository, the line has no
# URL and UNPUBLISHED gets the reason (unpublished_reason).
UNPUBLISHED=""
source_line() {
    local url rc=0
    url=$(published_repo "$2" "$3") || rc=$?
    if [ "$rc" -ne 0 ]; then
        UNPUBLISHED+="    $1 at $3: $(unpublished_reason "$2" "$3" "$rc")"$'\n'
    fi
    echo "$1 $url $3"
}
{
    source_line Wine "$WINE_SRC" "$wine_commit"
    echo "Mach9 $(mach9_repo) $(git -C "$REPO_DIR" rev-parse HEAD)"
    while IFS=: read -r name repo _ file _; do
        source_line "$name" "${!repo}" "$(source_commit "$file")"
    done <<< "$GIT_SOURCES"
} > "$SOURCES"

echo "==> Notes ($NOTES)"
sed 's/^/    /' "$NOTES"
echo "==> Sources ($SOURCES)"
sed 's/^/    /' "$SOURCES"
if [ -n "$UNPUBLISHED" ]; then
    echo "Error: these sources of $SOURCES are not published:"
    printf '%s' "$UNPUBLISHED"
    exit 1
fi
# Each line as tag-forks.sh will read it; an unpublished source stopped the
# script above already.
n=0
while IFS= read -r line; do
    n=$((n + 1))
    if ! sources_line_ok "$line"; then
        echo "Error: line $n of $SOURCES is not \"<name> <https repository URL> <full commit>\";"
        echo "its source has no public repository or no commit"
        exit 1
    fi
done < "$SOURCES"
