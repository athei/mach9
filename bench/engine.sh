#!/bin/bash
# engine.sh [<argument>...]: run the workloads of engine.c on the last
# release's engine and on a new bundle, in turns, and compare their times. The
# exit status is 0 when no workload is slower than its limit, 1 when one is,
# and 2 when anything is missing or fails, a workload included.
#
# The new bundle is dist/wine, or the one --bundle names. The base is the full
# bundle --base names. Without --base it is that of the release GitHub marks
# as the latest (the -dev tarball), which the script downloads with gh into
# build/perf/release and keeps there until there is a newer one.
#
# The programs are built for x86_64 and i686 into build/perf/programs with the
# llvm-mingw of MINGW_DIR. The comparison is the perf command of the
# conformance crate, which takes the arguments (cargo run -p conformance --
# perf --help) and keeps its two prefixes and its logs in build/perf too. The
# workloads that draw open no window, but every one is timed, so nothing else
# should run meanwhile.
set -eo pipefail
# Until the comparison starts, whatever ends the script is a setup error.
trap 'exit 2' EXIT

SCRIPT_DIR="$(cd "$(dirname "$0")/../bin" && pwd)"
# profile.sh says where the trees are and marks those this script makes.
# shellcheck source=../bin/lib/profile.sh
. "$SCRIPT_DIR/lib/profile.sh"
# shellcheck source=../bin/lib/sources.sh
. "$SCRIPT_DIR/lib/sources.sh"
path_setting MINGW_DIR /opt/llvm-mingw

PERF_DIR="$BUILD_TOP/perf"
PROGRAMS_DIR="$PERF_DIR/programs"
RELEASE_DIR="$PERF_DIR/release"

# fetch_release: make RELEASE_DIR/wine the full bundle of the latest release.
# RELEASE_DIR/TAG names the release once the bundle is complete.
fetch_release() {
    local repo tag tarball digest
    repo=$(github_name "$(mach9_repo)")
    tag=$(gh release view --repo "$repo" --json tagName --jq .tagName)
    if [ "$(cat "$RELEASE_DIR/TAG" 2>/dev/null)" = "$tag" ]; then
        return 0
    fi
    tarball="wine-$tag-macos-arm64-dev.tar.xz"
    echo "==> Downloading $tarball"
    claim_tree "$RELEASE_DIR" perf-release 1
    digest=$(gh release view "$tag" --repo "$repo" --json assets \
        --jq ".assets[] | select(.name == \"$tarball\") | .digest")
    gh release download "$tag" --repo "$repo" --pattern "$tarball" --dir "$RELEASE_DIR"
    if [ "sha256:$(shasum -a 256 "$RELEASE_DIR/$tarball" | cut -d ' ' -f 1)" != "$digest" ]; then
        echo "Error: $tarball does not have the digest of the release's asset, '$digest'"
        exit 2
    fi
    tar -xJf "$RELEASE_DIR/$tarball" -C "$RELEASE_DIR"
    rm "$RELEASE_DIR/$tarball"
    echo "$tag" > "$RELEASE_DIR/TAG"
}

# The crate is built in the repository, where cargo reads .cargo/config.toml,
# and its program runs in the caller's directory, which relative arguments
# start from.
conformance=$(cd "$REPO_DIR" && cargo build --quiet --locked -p conformance --bin conformance \
    --message-format=json-render-diagnostics | sed -n 's/.*"executable":"\([^"]*\)".*/\1/p')

base=()
case " $* " in
    *" --base "*|*" --base="*) ;;
    *)
        fetch_release
        base=(--base "$RELEASE_DIR/wine")
        ;;
esac

claim_tree "$PROGRAMS_DIR" perf-programs
for arch in x86_64 i686; do
    cc="$MINGW_DIR/bin/$arch-w64-mingw32-clang"
    if [ ! -x "$cc" ]; then
        echo "Error: no $cc"
        exit 2
    fi
    "$cc" -O2 -Wall -Wextra -o "$PROGRAMS_DIR/engine-$arch.exe" "$REPO_DIR/bench/engine.c"
    "$cc" -O2 -Wall -Wextra -o "$PROGRAMS_DIR/coldstart-$arch.exe" "$REPO_DIR/bench/coldstart.c" \
        -lcomctl32 -ld3d11 -ldxgi -lgdi32 -lole32 -lshell32 -lwinmm -lws2_32
done

exec "$conformance" perf "${base[@]}" --programs "$PROGRAMS_DIR" "$@"
