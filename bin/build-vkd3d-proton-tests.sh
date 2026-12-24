#!/bin/bash
set -e

# Builds vkd3d-proton's D3D12 test program, tests/d3d12.c and the files
# tests/meson.build compiles into it, as an x86_64 Windows executable for
# the vkd3d-proton suite of the conformance runner (docs/internals.md,
# vkd3d-proton suite), and stages it in VKD3D_PROTON_TESTS_DIST:
#
#   x86_64-windows/vkd3d-proton_test.exe   x86_64
#   share/licenses/vkd3d-proton-tests/
#                   the licences of vkd3d-proton and of the headers the
#                   program compiles in (LICENSES below)
#   KEY             what the dist was built from (dist_key in profile.sh)
#   COMMIT          the source commit
#   DESCRIBE        its `git describe --tags`
#
# The source is the same repository and ref as build-vkd3d-proton.sh's
# (VKD3D_PROTON_REPO, VKD3D_PROTON_REF of profile.sh), in a checkout of
# this script's own, configured with -Denable_tests=true and C code compiled
# with -ffp-contract=off (Meson trees below).
#
# A Windows build of the program loads d3d12.dll by name (LoadLibraryA in
# get_d3d12_pfn_ of tests/d3d12_crosstest.h; the import of mingw's
# libd3d12.a names the same DLL) and links mingw's dxgi. So under Wine it
# gets the d3d12.dll and dxgi.dll of the trees compatdb prepends to the
# search path: DXMT's dxgi.dll with vkd3d-proton under dxgi=dxmt-vkd3d and
# with Mullion's D3D12 under dxgi=dxmt-mullion. Nothing else may sit beside the executable,
# which is why its directory holds it alone: Wine loads a DLL found in the
# executable's directory as a native DLL before any tree.
#
# The executable is named vkd3d-proton_test.exe, the `<suite>_test.exe` of
# the runner's other suites, under which compatdb's log names the process.
# It is x86_64 code, as an x64 game is, and runs as ARM64EC with its
# d3d12.dll. There is no i386 build: D3D12 is 64-bit only in the bundle
# (build-vkd3d-proton.sh). It links the mingw runtime statically
# (vkd3d-proton's meson.build), which the stage step checks.
#
# Not part of build-wine.sh, and the bundle does not carry the dist. It
# needs no Wine build. Nothing is built when VKD3D_PROTON_TESTS_DIST is
# complete and has the KEY this run would write (skip_current_dist in
# profile.sh). --clean clones vkd3d-proton again and builds the tree and
# VKD3D_PROTON_TESTS_DIST from scratch. --print-key prints that KEY and
# exits (print_dist_key).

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
# shellcheck source=lib/licenses.sh
. "$SCRIPT_DIR/lib/licenses.sh"

# The tree: the checkout and the meson tree. Set here rather than in
# profile.sh, which every component's KEY hashes, since only this script
# and the runner use them; the runner takes the same default.
path_setting VKD3D_PROTON_TESTS_BUILD_DIR "$BUILD_TOP/vkd3d-proton-tests"
path_setting VKD3D_PROTON_TESTS_DIST "$VKD3D_PROTON_TESTS_BUILD_DIR/dist"
SRC="$VKD3D_PROTON_TESTS_BUILD_DIR/src"
EXE=vkd3d-proton_test.exe

# The licence texts of what the program is built from (stage_licenses in
# licenses.sh): vkd3d-proton's own and the Khronos headers it compiles in.
LICENSES="LICENSE=LICENSE
COPYING=COPYING
spirv-headers.txt=khronos/SPIRV-Headers/LICENSE
vulkan-headers.md=khronos/Vulkan-Headers/LICENSE.md
vulkan-headers-LICENSES=khronos/Vulkan-Headers/LICENSES"

if [ -z "$VKD3D_PROTON_REF" ]; then
    echo "Error: $PINS_DIR/vkd3d-proton-src.ref is empty"
    exit 1
fi

for tool in git meson ninja; do
    if ! command -v "$tool" >/dev/null; then
        echo "Error: $tool not found (brew install $tool)"
        exit 1
    fi
done
# vkd3d-proton's meson.build looks for it whatever it builds.
GLSLANG=$(command -v glslang || command -v glslangValidator || true)
if [ -z "$GLSLANG" ]; then
    echo "Error: glslang not found (brew install glslang)"
    exit 1
fi

# ── Dist ────────────────────────────────────────────────────────────────
# vkd3d_proton_tests_key <commit>: the KEY of a VKD3D_PROTON_TESTS_DIST built
# from <commit>, with llvm-mingw's clang and release, whose headers and
# runtime the program is built with, and glslang, which the configure step
# runs.
vkd3d_proton_tests_key() {
    dist_key --hash "$SCRIPT_DIR/lib/licenses.sh" "$SCRIPT_DIR/build-vkd3d-proton-tests.sh" \
        "vkd3d-proton=$1" "$(mingw_key)" "glslang=$(cc_version "$GLSLANG")"
}
WANT=$(src_ref_commit "$VKD3D_PROTON_REF" "$VKD3D_PROTON_REPO")
print_dist_key "$WANT" "$(ref_source VKD3D_PROTON_REF vkd3d-proton-src.ref) ($VKD3D_PROTON_REF) in $VKD3D_PROTON_REPO" vkd3d_proton_tests_key

claim_tree "$VKD3D_PROTON_TESTS_BUILD_DIR" vkd3d-proton-tests
if [ "$CLEAN" -eq 1 ]; then
    echo "==> Cleaning the vkd3d-proton test trees..."
    remove_tree "$SRC" "$VKD3D_PROTON_TESTS_BUILD_DIR/win64"
fi
# VKD3D_PROTON_TESTS_DIST is inside VKD3D_PROTON_TESTS_BUILD_DIR unless
# overridden, so it is claimed on its own, and so is its .part below.
claim_tree "$VKD3D_PROTON_TESTS_DIST" vkd3d-proton-tests-dist "$CLEAN"
skip_current_dist "$VKD3D_PROTON_TESTS_DIST" "vkd3d-proton's tests" "$WANT" vkd3d_proton_tests_key

# Appended, never prepended, as in build-vkd3d-proton.sh: llvm-mingw's bin/
# has an unprefixed clang that would replace Apple's as the native
# compiler. The cross files name the tools without a path, so each must
# resolve into llvm-mingw, and no unprefixed widl may take the place of the
# prefixed one.
export PATH="$PATH:$MINGW_DIR/bin"
for tool in gcc g++ ar strip widl windres; do
    if [ "$(command -v "x86_64-w64-mingw32-$tool")" != "$MINGW_DIR/bin/x86_64-w64-mingw32-$tool" ]; then
        echo "Error: x86_64-w64-mingw32-$tool does not resolve to $MINGW_DIR/bin"
        echo "  (found: $(command -v "x86_64-w64-mingw32-$tool" || echo nothing))"
        exit 1
    fi
done
if command -v widl >/dev/null; then
    echo "Error: $(command -v widl) would take the place of llvm-mingw's widl; remove it from PATH"
    exit 1
fi
if [ ! -x "$MINGW_DIR/bin/llvm-readobj" ]; then
    echo "Error: no llvm-readobj in $MINGW_DIR/bin"
    exit 1
fi

# ── Source ──────────────────────────────────────────────────────────────
# As in build-vkd3d-proton.sh: a scratch clone forced to the ref on every
# run that builds, with vkd3d-proton's own tags for `git describe` and
# without the lightweight mach9-* ones, and the submodules at the commits
# the ref records.
echo "==> vkd3d-proton source: $VKD3D_PROTON_REPO $VKD3D_PROTON_REF"
if [ ! -e "$SRC/.git" ]; then
    GIT_TERMINAL_PROMPT=0 git clone --quiet --no-checkout "$VKD3D_PROTON_REPO" "$SRC"
fi
check_own_repo "$SRC"
GIT_TERMINAL_PROMPT=0 git -C "$SRC" fetch --quiet --force --tags "$VKD3D_PROTON_REPO" '^refs/tags/mach9-*'
GIT_TERMINAL_PROMPT=0 git -C "$SRC" fetch --quiet "$VKD3D_PROTON_REPO" "$VKD3D_PROTON_REF"
git -C "$SRC" for-each-ref --format='delete %(refname)' 'refs/tags/mach9-*' |
    git -C "$SRC" update-ref --stdin
git -C "$SRC" -c advice.detachedHead=false checkout --quiet --force --detach FETCH_HEAD
GIT_TERMINAL_PROMPT=0 git -C "$SRC" submodule update --quiet --init --recursive --force --depth 1
if git -C "$SRC" submodule status --recursive | grep '^[-+U]' >/dev/null; then
    echo "Error: vkd3d-proton submodules do not match $VKD3D_PROTON_REF:"
    git -C "$SRC" submodule status --recursive | grep '^[-+U]'
    exit 1
fi
COMMIT=$(git -C "$SRC" rev-parse HEAD)
DESCRIBE=$(git -C "$SRC" describe --always --tags)
echo "    at $COMMIT ($DESCRIBE)"

# ── Meson trees ─────────────────────────────────────────────────────────
# tests_setup <dir> <cross-file>: configure a tree with the tests, again from
# scratch whenever the commit, its options, llvm-mingw's clang or glslang
# differ from what it was configured with.
#
# -ffp-contract=off: clang's default, on, contracts a * b + c into a fused
# multiply-add, also when it folds constants. test_precise_mad computes the
# unfused result a precise mad must give in C that way, so with contraction
# its expected MAD equals its expected FMA and the test checks nothing.
# The cross files set no c_args, and vkd3d-proton adds its own flags as
# project arguments, which this option does not replace.
CLANG_VERSION=$("$MINGW_DIR/bin/clang" --version | head -n 1)
GLSLANG_VERSION=$("$GLSLANG" --version | head -n 1)
tests_setup() {
    local dir="$1" cross="$2" key
    set -- --buildtype release -Denable_tests=true -Dc_args=-ffp-contract=off
    key="$COMMIT $cross $* clang=$CLANG_VERSION glslang=$GLSLANG_VERSION"
    if [ "$(cat "$dir/.setup-key" 2>/dev/null)" != "$key" ]; then
        remove_tree "$dir"
        meson setup "$dir" "$SRC" --cross-file "$SRC/$cross" "$@" >/dev/null
        echo "$key" > "$dir/.setup-key"
    fi
}

echo "==> Building vkd3d-proton's x86_64 d3d12 test program..."
tests_setup "$VKD3D_PROTON_TESTS_BUILD_DIR/win64" build-win64.txt
ninja -C "$VKD3D_PROTON_TESTS_BUILD_DIR/win64" tests/d3d12.exe

# ── Stage ───────────────────────────────────────────────────────────────
# Into VKD3D_PROTON_TESTS_DIST.part, renamed into place once checked, so an
# interrupted run never leaves a dist that looks complete.
echo "==> Staging the test program into $VKD3D_PROTON_TESTS_DIST..."
part="$VKD3D_PROTON_TESTS_DIST.part"
claim_tree "$part" vkd3d-proton-tests-dist 1
mkdir -p "$part/x86_64-windows"
f="$part/x86_64-windows/$EXE"
cp "$VKD3D_PROTON_TESTS_BUILD_DIR/win64/tests/d3d12.exe" "$f"

# It must be x86_64 code and import no DLL of the mingw runtime (libc++,
# libunwind, libwinpthread), which no Wine prefix has: those are lib*.dll,
# and every DLL Wine provides has another name.
if [ "$(pe_machine "$f")" != 8664 ]; then
    echo "Error: x86_64-windows/$EXE has the PE machine $(pe_machine "$f"), not 8664"
    exit 1
fi
imports=$("$MINGW_DIR/bin/llvm-readobj" --coff-imports "$f" | sed -n 's/^ *Name: \(.*\.dll\)$/\1/p' | sort -fu)
if echo "$imports" | grep -qi '^lib'; then
    echo "Error: x86_64-windows/$EXE imports a DLL of the mingw runtime:"
    echo "$imports" | grep -i '^lib'
    exit 1
fi
echo "    x86_64-windows/$EXE: imports $(echo "$imports" | tr '\n' ' ')"

stage_licenses "$SRC" "$part/share/licenses/vkd3d-proton-tests" "$LICENSES"
echo "$DESCRIBE" > "$part/DESCRIBE"
vkd3d_proton_tests_key "$COMMIT" > "$part/KEY"
# Written last, so a staged directory without it is an incomplete one.
echo "$COMMIT" > "$part/COMMIT"
remove_tree "$VKD3D_PROTON_TESTS_DIST"
mv "$part" "$VKD3D_PROTON_TESTS_DIST"
echo "==> vkd3d-proton's test program $DESCRIBE staged in $VKD3D_PROTON_TESTS_DIST."
