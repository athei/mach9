#!/bin/bash
set -e

# Builds Mullion's own tests, for the mullion suite of the conformance
# runner (docs/internals.md, Mullion suite), in MULLION_TESTS_BUILD_DIR:
#
#   src/          Mullion at MULLION_REF of MULLION_REPO, the ref and
#                 repository build-mullion.sh builds the bundle's Mullion
#                 from; its tests/run.py runs the tests, its
#                 tests/compilers.py fetches Microsoft's shader compilers
#   arm64x/       the meson tree, configured with -Denable_tests=true and
#                 -Db_ndebug=false (Mullion's docs/TESTING.md 2.1), the
#                 tree tests/run.py takes as --build
#   TESTS         one line per test the tree declares:
#                 <name> <timeout in seconds> <program>
#   KEY           what the tree was built from (dist_key in profile.sh)
#   COMMIT        the source commit, written last
#
# The tree is the 64-bit one of build-mullion.sh, with the same options
# and the tests: its test programs are ARM64X, and run.py runs them as
# native ARM64 programs. run.py reads the tree's meson-info, which holds
# absolute paths, so the tree is not staged elsewhere. The runner runs
# run.py with --no-install, so the tests load the bundle's Mullion, not the
# libraries built here; run.py still reads those to tell which tests load
# D3D12 and to set their DLL overrides, so the whole tree is built.
#
# The tree links against an installed Wine, MULLION_TESTS_WINE (the bundle
# dist/wine by default; any full bundle carries Wine's SDK), through
# Mullion's -Dwine_install_path, so it needs no Wine build tree. The test
# programs link no Wine library, so the KEY leaves that Wine out.
#
# Not part of build-wine.sh, and the bundle does not carry the tree.
# Nothing is built when MULLION_TESTS_BUILD_DIR is complete and has the
# KEY this run would write (skip_current_dist in profile.sh). --clean
# clones Mullion again and builds the tree from scratch. --print-key prints
# that KEY and exits (print_dist_key).

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"

CLEAN=0
PRINT_KEY=0
while [ $# -gt 0 ]; do
    case "$1" in
        --clean) CLEAN=1; shift ;;
        --print-key) PRINT_KEY=1; shift ;;
        *) echo "Usage: $0 [--clean | --print-key]"; exit 1 ;;
    esac
done

# shellcheck source=lib/profile.sh
. "$SCRIPT_DIR/lib/profile.sh"
path_setting MINGW_DIR /opt/llvm-mingw
# shellcheck source=../pins/redist.env
. "$PINS_DIR/redist.env"
# shellcheck source=lib/licenses.sh
. "$SCRIPT_DIR/lib/licenses.sh"
# shellcheck source=lib/llvm.sh
. "$SCRIPT_DIR/lib/llvm.sh"

# Set here rather than in profile.sh, which every component's KEY hashes,
# since only this script and the runner use them; the runner takes the
# same default.
path_setting MULLION_TESTS_BUILD_DIR "$BUILD_TOP/mullion-tests"
path_setting MULLION_TESTS_WINE "$BUNDLE_DEST/wine"
SRC="$MULLION_TESTS_BUILD_DIR/src"
TREE="$MULLION_TESTS_BUILD_DIR/arm64x"

if [ -z "$MULLION_REF" ]; then
    echo "Error: $PINS_DIR/mullion-src.ref is empty"
    exit 1
fi

for tool in git meson ninja cmake python3 xxd; do
    if ! command -v "$tool" >/dev/null; then
        echo "Error: $tool not found (brew install $tool)"
        exit 1
    fi
done
if ! xcrun -sdk macosx -f metal >/dev/null 2>&1; then
    echo "Error: no Metal compiler (xcrun metal); install Xcode and its Metal toolchain"
    exit 1
fi

# ── Tree ────────────────────────────────────────────────────────────────
# mullion_tests_key <commit>: the KEY of a tree built from <commit>, with
# what build-mullion.sh's mullion_key names but the Wine: the LLVM commit,
# llvm-mingw, Apple's clang (LLVM and NATIVE_RT), the macOS SDK, the Metal
# compiler and the floor.
mullion_tests_key() {
    dist_key --hash "$SCRIPT_DIR/lib/llvm.sh" "$SCRIPT_DIR/build-mullion-tests.sh" \
        "mullion=$1" "llvm=$LLVM23_GIT_COMMIT" "$(mingw_key)" \
        "cc=$(cc_version /usr/bin/clang)" "$(sdk_key)" \
        "metal=$(xcrun -sdk macosx metal --version 2>/dev/null | head -n 1)" "floor=$MACOS_FLOOR"
}
WANT=$(src_ref_commit "$MULLION_REF" "$MULLION_REPO")
print_dist_key "$WANT" "$(ref_source MULLION_REF mullion-src.ref) ($MULLION_REF) in $MULLION_REPO" mullion_tests_key

claim_tree "$MULLION_TESTS_BUILD_DIR" mullion-tests
if [ "$CLEAN" -eq 1 ]; then
    echo "==> Cleaning the Mullion test trees..."
    remove_tree "$SRC" "$TREE"
    rm -f "$MULLION_TESTS_BUILD_DIR/COMMIT" "$MULLION_TESTS_BUILD_DIR/KEY" "$MULLION_TESTS_BUILD_DIR/TESTS"
fi
skip_current_dist "$MULLION_TESTS_BUILD_DIR" "Mullion's tests" "$WANT" mullion_tests_key
# A tree without COMMIT is incomplete; one that fails from here on is.
rm -f "$MULLION_TESTS_BUILD_DIR/COMMIT"

WINE_INSTALL="$MULLION_TESTS_WINE/lib/wine"
for f in "$MULLION_TESTS_WINE/bin/winebuild" "$WINE_INSTALL/$PE64_DIR/libwinecrt0.a" \
         "$WINE_INSTALL/$PE64_DIR/libntdll.a" "$WINE_INSTALL/$PE64_DIR/libdbghelp.a" \
         "$WINE_INSTALL/$UNIX_DIR/winemac.so" "$WINE_INSTALL/$UNIX_DIR/ntdll.so"; do
    if [ ! -f "$f" ]; then
        echo "Error: $f not found: MULLION_TESTS_WINE ($MULLION_TESTS_WINE) is no full bundle"
        exit 1
    fi
done

# Appended, never prepended, and each cross tool checked, as in
# build-mullion.sh.
export PATH="$PATH:$MINGW_DIR/bin"
for tool in gcc g++ ar strip windres; do
    if [ "$(command -v "arm64ec-w64-mingw32-$tool")" != "$MINGW_DIR/bin/arm64ec-w64-mingw32-$tool" ]; then
        echo "Error: arm64ec-w64-mingw32-$tool does not resolve to $MINGW_DIR/bin"
        echo "  (found: $(command -v "arm64ec-w64-mingw32-$tool" || echo nothing))"
        exit 1
    fi
done

native_clang23
ensure_llvm23

# ── Source ──────────────────────────────────────────────────────────────
# As in build-mullion.sh: a scratch clone forced to the ref on every run
# that builds, with every tag, since Mullion's version is its `git describe`.
echo "==> Mullion source: $MULLION_REPO $MULLION_REF"
if [ ! -e "$SRC/.git" ]; then
    GIT_TERMINAL_PROMPT=0 git clone --quiet --no-checkout "$MULLION_REPO" "$SRC"
fi
check_own_repo "$SRC"
GIT_TERMINAL_PROMPT=0 git -C "$SRC" fetch --quiet --force --tags "$MULLION_REPO"
GIT_TERMINAL_PROMPT=0 git -C "$SRC" fetch --quiet "$MULLION_REPO" "$MULLION_REF"
git -C "$SRC" -c advice.detachedHead=false checkout --quiet --force --detach FETCH_HEAD
GIT_TERMINAL_PROMPT=0 git -C "$SRC" submodule update --quiet --init --recursive --force
COMMIT=$(git -C "$SRC" rev-parse HEAD)
echo "    at $COMMIT ($(git -C "$SRC" describe --always))"
for f in tests/run.py tests/compilers.py; do
    if [ ! -f "$SRC/$f" ]; then
        echo "Error: $MULLION_REF has no $f"
        exit 1
    fi
done

# ── Meson tree ──────────────────────────────────────────────────────────
# Configured again from scratch whenever the commit, the options, the Wine
# it links against, the LLVM commit, the native compiler or llvm-mingw's
# clang differ from what it was configured with, as mullion_setup in
# build-mullion.sh does.
CLANG_VERSION=$("$MINGW_DIR/bin/clang" --version | head -n 1)
# Without Mullion's Direct3D 9, which the bundle does not have, and its tests.
set -- --buildtype release -Db_ndebug=false -Denable_tests=true \
    -Denable_d3d12=true -Denable_d3d9=false -Denable_nvngx=true -Denable_nvapi=true \
    -Dbuild.c_link_args="$NATIVE_RT" -Dbuild.cpp_link_args="$NATIVE_RT" \
    -Dnative_llvm_path="$MULLION_LLVM" -Dwine_install_path="$MULLION_TESTS_WINE"
key="$COMMIT llvm=$(cat "$MULLION_LLVM/COMMIT") $* cc=$CC_FOR_BUILD clang=$CLANG_VERSION"
if [ "$(cat "$TREE/.setup-key" 2>/dev/null)" != "$key" ]; then
    remove_tree "$TREE"
    meson setup "$TREE" "$SRC" --cross-file "$SRC/build-arm64ec.txt" "$@" > "$TREE.setup.log" \
        || { cat "$TREE.setup.log"; exit 1; }
    echo "$key" > "$TREE/.setup-key"
fi
echo "==> Building Mullion with its tests..."
ninja -C "$TREE"

# ── Check and list ──────────────────────────────────────────────────────
# run.py gives every DLL of the tree that is not a Wine builtin a native
# override, under which the bundle's builtin of that name would not load.
for f in "$TREE"/src/*/*.dll; do
    head -c 128 "$f" | grep -qa "Wine builtin DLL" \
        || { echo "Error: ${f#"$TREE"/} is not marked as a Wine builtin"; exit 1; }
done
# TESTS, from meson's list of the tests. Each test program the runner runs
# in Wine, a .exe, must be ARM64 (an ARM64X image says aa64 too), and every
# name a key of the runner's baselines, a C name.
python3 - "$TREE/meson-info/intro-tests.json" "$MULLION_TESTS_BUILD_DIR/TESTS.part" <<'EOF'
import json, re, sys
tests = json.load(open(sys.argv[1]))
if not tests:
    sys.exit(f"{sys.argv[1]} lists no test")
with open(sys.argv[2], "w") as out:
    for test in tests:
        name, program = test["name"], test["cmd"][0]
        if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name):
            sys.exit(f"the test name {name!r} is not a C name")
        if any(c.isspace() for c in program):
            sys.exit(f"the program of {name}, {program!r}, holds white space")
        out.write(f"{name} {int(test['timeout'])} {program}\n")
EOF
sed -n 's/^[^ ]* [0-9]* \(.*\.exe\)$/\1/p' "$MULLION_TESTS_BUILD_DIR/TESTS.part" | sort -u |
    while read -r f; do
        [ "$(pe_machine "$f")" = aa64 ] \
            || { echo "Error: $f has the PE machine $(pe_machine "$f"), not aa64"; exit 1; }
    done
mv "$MULLION_TESTS_BUILD_DIR/TESTS.part" "$MULLION_TESTS_BUILD_DIR/TESTS"
echo "    $(grep -c '\.exe$' "$MULLION_TESTS_BUILD_DIR/TESTS") tests run in Wine, $(grep -vc '\.exe$' "$MULLION_TESTS_BUILD_DIR/TESTS") on the host"
mullion_tests_key "$COMMIT" > "$MULLION_TESTS_BUILD_DIR/KEY"
# Written last, so a tree without it is an incomplete one.
echo "$COMMIT" > "$MULLION_TESTS_BUILD_DIR/COMMIT"
echo "==> Mullion's tests at $COMMIT built in $MULLION_TESTS_BUILD_DIR."
