#!/bin/bash
set -e

# Builds Mullion for the bundle from athei/mullion (upstream Mullion with our
# commits on top; MULLION_REPO names another repository) at the ref in
# mullion-src.ref (a branch, tag or commit; MULLION_REF names another one)
# and stages it in MULLION_DIST, in the layout of a Wine install's lib/wine:
#
#   aarch64-windows/{dxgi,d3d10core,d3d11,winemetal}.dll   ARM64X
#   aarch64-windows/{d3d12,d3d12core}.dll                  ARM64X
#   aarch64-windows/{nvngx,nvapi64}.dll                    ARM64X
#   i386-windows/{dxgi,d3d10core,d3d11,winemetal}.dll      i386
#   aarch64-unix/winemetal.so
#   share/licenses/mullion/
#                the licences of Mullion, of the code it carries from
#                elsewhere and of the LLVM winemetal.so links (LICENSES
#                below), which the bundle step installs
#   KEY          what the dist was built from (dist_key in profile.sh)
#   COMMIT       the source commit
#   DESCRIBE     its `git describe`, the version string Mullion builds into
#                d3d11.dll and d3d12core.dll
#   WINE_COMMIT  the Wine source commit it was linked against
#
# Called by build-wine.sh, after the Wine build and the Wine SDK, which this
# links against. bundle-wine.sh installs from MULLION_DIST into the mullion tree.
#
# Mullion is a fork of DXMT and builds as DXMT does (build-dxmt.sh): the
# 64-bit DLLs and winemetal.so come out of one meson tree with Mullion's
# build-arm64ec.txt, whose -marm64x makes the DLLs ARM64X, linked against the
# Wine build tree; the i386 DLLs come out of a second tree with
# build-win32.txt, linked against the Wine SDK. Unlike DXMT it has D3D12 of
# its own, which it builds for 64-bit only, and it presents its swapchains
# itself. Its NVIDIA DLLs are 64-bit only, as DXMT's. Upstream's
# dxgi.dll adds the certificate Mullion signs nvngx.dll with to a prefix's
# Root store; ours is built without it, since the bundle signs nvngx.dll
# with its own.
#
# Its winemetal.so does not go into the default unix dir, where DXMT's lies
# under the same name: Wine looks up the unix library of a builtin in the
# <unix> dir beside the <pe> dir it loaded the DLL from, here the mullion
# tree's. Mullion links it against winemac.so and ntdll.so by @rpath, with
# the rpaths @loader_path/ and @loader_path/../../, which find them only from
# the default unix dir, so the link adds MULLION_RPATH, the default unix dir
# seen from the tree's.
#
# winemetal.so's shader compiler links LLVM 15 statically, the same release
# DXMT's does, so both use the libraries in DXMT_LLVM (redist.env pins
# them; ensure_llvm15 in lib/llvm15.sh builds them when they are missing)
# instead of two copies.
#
# Nothing is built when MULLION_DIST is complete and has the KEY this run
# would write (skip_current_dist in profile.sh). --clean wipes the Mullion
# checkout, trees and MULLION_DIST first. --print-key prints that KEY and
# exits (print_dist_key); it needs the Wine source, not the Wine build.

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

# profile.sh names the Wine build tree and SDK to link against, MULLION_REPO,
# MULLION_REF, MULLION_BUILD_DIR, MULLION_DIST, DXMT_LLVM and the floor;
# redist.env pins LLVM.
# shellcheck source=lib/profile.sh
. "$SCRIPT_DIR/lib/profile.sh"
path_setting MINGW_DIR /opt/llvm-mingw
# shellcheck source=../pins/redist.env
. "$PINS_DIR/redist.env"
# shellcheck source=lib/licenses.sh
. "$SCRIPT_DIR/lib/licenses.sh"
# shellcheck source=lib/llvm15.sh
. "$SCRIPT_DIR/lib/llvm15.sh"

# The licence texts of what the staged files are built from, as
# <staged name>=<source in the checkout> (stage_licenses in licenses.sh):
# Mullion's own (LGPL), DXMT's notice and the MIT licence of DXMT's releases
# up to v0.80, which Mullion keeps in docs/licenses, the zlib licence of the
# code DXMT took from DXVK, the header of Microsoft's DXBC parser in
# libs/DXBCParser, which names the MIT licence, and the MIT header of
# NVIDIA's NVAPI headers in external/nvapi, which nvapi64.dll is built with.
# LLVM's licence comes from DXMT_LLVM.
LICENSES="LICENSE=LICENSE
dxmt.txt=docs/licenses/dxmt.txt
dxmt-mit.txt=docs/licenses/dxmt-mit.txt
dxvk.LICENSE=src/util/dxvk.LICENSE
dxbcparser.txt=notice:libs/DXBCParser/ShaderBinary.cpp
nvapi.txt=notice:external/nvapi/nvapi.h"

if [ -z "$MULLION_REF" ]; then
    echo "Error: $PINS_DIR/mullion-src.ref is empty"
    exit 1
fi

MULLION_SRC="$MULLION_BUILD_DIR/src"
PE_DLLS="dxgi d3d10core d3d11 winemetal"
PE64_ONLY_DLLS="d3d12 d3d12core nvngx nvapi64"
# The default unix dir as winemetal.so sees it from the mullion tree,
# lib/wine/dxgi/mullion/<unix>.
MULLION_RPATH="@loader_path/../../../$UNIX_DIR"

# ── Preflight ───────────────────────────────────────────────────────────
for tool in git meson ninja cmake xxd; do
    if ! command -v "$tool" >/dev/null; then
        echo "Error: $tool not found (brew install $tool)"
        exit 1
    fi
done
if ! xcrun -sdk macosx -f metal >/dev/null 2>&1; then
    echo "Error: no Metal compiler (xcrun metal); install Xcode and its Metal toolchain"
    exit 1
fi

# ── Dist ────────────────────────────────────────────────────────────────
# mullion_key <commit>: the KEY of a MULLION_DIST built from <commit>, with
# what mullion_setup below configures a tree again for, as dxmt_key in
# build-dxmt.sh: the Wine commit, the LLVM commit, llvm-mingw, build-wine.sh,
# Apple's clang, the macOS SDK, the Metal compiler and the floor.
WINE_COMMIT=$(wine_src_commit)
mullion_key() {
    dist_key --hash "$SCRIPT_DIR/build-wine.sh" --hash "$SCRIPT_DIR/lib/licenses.sh" \
        --hash "$SCRIPT_DIR/lib/llvm15.sh" "$SCRIPT_DIR/build-mullion.sh" "mullion=$1" \
        "wine=$WINE_COMMIT" "llvm=$LLVM15_GIT_COMMIT" "$(mingw_key)" \
        "cc=$(cc_version /usr/bin/clang)" "$(sdk_key)" \
        "metal=$(xcrun -sdk macosx metal --version 2>/dev/null | head -n 1)" "floor=$MACOS_FLOOR"
}
MULLION_WANT=$(src_ref_commit "$MULLION_REF" "$MULLION_REPO")
print_dist_key "$MULLION_WANT" "$(ref_source MULLION_REF mullion-src.ref) ($MULLION_REF) in $MULLION_REPO" mullion_key

claim_tree "$MULLION_BUILD_DIR" mullion
if [ "$CLEAN" -eq 1 ]; then
    echo "==> Cleaning the Mullion trees..."
    remove_tree "$MULLION_SRC" "$MULLION_BUILD_DIR/arm64x" "$MULLION_BUILD_DIR/win32"
fi
claim_tree "$MULLION_DIST" mullion-dist "$CLEAN"
# As in build-dxmt.sh: a dist built against a Wine source with uncommitted
# changes is never taken as current.
case "$WINE_COMMIT" in
    *-dirty) ;;
    *) skip_current_dist "$MULLION_DIST" Mullion "$MULLION_WANT" mullion_key ;;
esac

if [ ! -f "$BUILD_DIR/Makefile" ]; then
    echo "Error: no Wine build at $BUILD_DIR (run build-wine.sh first)"
    exit 1
fi
for f in dlls/winemac.drv/winemac.so dlls/ntdll/ntdll.so \
         "dlls/ntdll/$PE64_DIR/libntdll.a" "dlls/dbghelp/$PE64_DIR/libdbghelp.a" \
         "libs/winecrt0/$PE64_DIR/libwinecrt0.a" tools/winebuild/winebuild; do
    if [ ! -f "$BUILD_DIR/$f" ]; then
        echo "Error: $BUILD_DIR/$f not found (run build-wine.sh first)"
        exit 1
    fi
done
if [ "$(cat "$WINE_SDK_DIR/WINE_COMMIT" 2>/dev/null)" != "$WINE_COMMIT" ]; then
    echo "Error: the Wine SDK at $WINE_SDK_DIR is for $(cat "$WINE_SDK_DIR/WINE_COMMIT" 2>/dev/null || echo nothing),"
    echo "but $WINE_SRC is at $WINE_COMMIT (run build-wine.sh)"
    exit 1
fi
for f in bin/winebuild lib/wine/i386-windows/libwinecrt0.a; do
    if [ ! -f "$WINE_SDK_DIR/$f" ]; then
        echo "Error: the Wine SDK at $WINE_SDK_DIR has no $f (run build-wine.sh)"
        exit 1
    fi
done

# Appended, never prepended, and each cross tool checked, as in
# build-dxmt.sh.
export PATH="$PATH:$MINGW_DIR/bin"
for triple in i686-w64-mingw32 arm64ec-w64-mingw32; do
    for tool in gcc g++ ar strip windres; do
        if [ "$(command -v "$triple-$tool")" != "$MINGW_DIR/bin/$triple-$tool" ]; then
            echo "Error: $triple-$tool does not resolve to $MINGW_DIR/bin"
            echo "  (found: $(command -v "$triple-$tool" || echo nothing))"
            exit 1
        fi
    done
done
if [ ! -x "$MINGW_DIR/bin/llvm-readobj" ]; then
    echo "Error: no llvm-readobj in $MINGW_DIR/bin"
    exit 1
fi

# ── LLVM 15 ─────────────────────────────────────────────────────────────
ensure_llvm15

# ── Mullion source ──────────────────────────────────────────────────────
# MULLION_SRC is this script's own scratch clone, forced to the ref fetched
# from MULLION_REPO by URL on every run that builds, with every tag, as in
# build-dxmt.sh: Mullion's version is its `git describe`.
echo "==> Mullion source: $MULLION_REPO $MULLION_REF"
if [ ! -e "$MULLION_SRC/.git" ]; then
    GIT_TERMINAL_PROMPT=0 git clone --quiet --no-checkout "$MULLION_REPO" "$MULLION_SRC"
fi
check_own_repo "$MULLION_SRC"
GIT_TERMINAL_PROMPT=0 git -C "$MULLION_SRC" fetch --quiet --force --tags "$MULLION_REPO"
GIT_TERMINAL_PROMPT=0 git -C "$MULLION_SRC" fetch --quiet "$MULLION_REPO" "$MULLION_REF"
git -C "$MULLION_SRC" -c advice.detachedHead=false checkout --quiet --force --detach FETCH_HEAD
GIT_TERMINAL_PROMPT=0 git -C "$MULLION_SRC" submodule update --quiet --init --recursive --force
MULLION_COMMIT=$(git -C "$MULLION_SRC" rev-parse HEAD)
MULLION_DESCRIBE=$(git -C "$MULLION_SRC" describe --always)
echo "    at $MULLION_COMMIT ($MULLION_DESCRIBE)"

# ── Meson trees ─────────────────────────────────────────────────────────
# mullion_setup <dir> <cross-file> <option>...: configure a Mullion tree, again
# from scratch whenever the Mullion commit, the Wine commit, the LLVM commit,
# the options or llvm-mingw's clang differ from what it was configured with,
# as dxmt_setup in build-dxmt.sh does.
CLANG_VERSION=$("$MINGW_DIR/bin/clang" --version | head -n 1)
mullion_setup() {
    local dir="$1" cross="$2" key
    shift 2
    key="$MULLION_COMMIT wine=$WINE_COMMIT llvm=$(cat "$DXMT_LLVM/COMMIT") $cross $* clang=$CLANG_VERSION"
    if [ "$(cat "$dir/.setup-key" 2>/dev/null)" != "$key" ]; then
        remove_tree "$dir"
        meson setup "$dir" "$MULLION_SRC" --cross-file "$MULLION_SRC/$cross" \
            --buildtype release -Dnative_llvm_path="$DXMT_LLVM" "$@" >/dev/null
        echo "$key" > "$dir/.setup-key"
    fi
}

# The PE DLLs and the custom targets that run `winebuild --builtin` on them.
PE_TARGETS=(src/dxgi/dxgi.dll.postproc src/d3d10/d3d10core.dll.postproc
            src/d3d11/d3d11.dll.postproc src/winemetal/winemetal.dll.postproc)

# The 64-bit tree: the ARM64X DLLs, D3D12 and the NVIDIA ones included, and
# winemetal.so, a native target whose link gets MULLION_RPATH.
echo "==> Building Mullion's ARM64X PE DLLs and arm64 winemetal.so..."
mullion_setup "$MULLION_BUILD_DIR/arm64x" build-arm64ec.txt -Dwine_build_path="$BUILD_DIR" \
    -Denable_d3d12=true -Denable_nvngx=true -Denable_nvapi=true -Dtrust_ngx_certificate=false \
    -Dbuild.c_link_args="-Wl,-rpath,$MULLION_RPATH" -Dbuild.cpp_link_args="-Wl,-rpath,$MULLION_RPATH"
ninja -C "$MULLION_BUILD_DIR/arm64x" "${PE_TARGETS[@]}" \
    src/d3d12/d3d12.dll.postproc src/d3d12/d3d12core.dll.postproc \
    src/nvngx/nvngx.dll.postproc src/nvapi/nvapi64.dll.postproc src/winemetal/unix/winemetal.so

echo "==> Building Mullion's i386 PE DLLs..."
mullion_setup "$MULLION_BUILD_DIR/win32" build-win32.txt -Dwine_install_path="$WINE_SDK_DIR" \
    -Dtrust_ngx_certificate=false
ninja -C "$MULLION_BUILD_DIR/win32" "${PE_TARGETS[@]}"

# ── Stage ───────────────────────────────────────────────────────────────
# Staged next to MULLION_DIST and renamed into place once complete and
# checked, as build-vkd3d-proton.sh does.
echo "==> Staging Mullion into $MULLION_DIST..."
part="$MULLION_DIST.part"
claim_tree "$part" mullion-dist 1
mkdir -p "$part/$PE64_DIR" "$part/i386-windows" "$part/$UNIX_DIR"
srcdir() {
    case $1 in
        d3d10core) echo d3d10 ;;
        d3d12core) echo d3d12 ;;
        nvapi64) echo nvapi ;;
        *) echo "$1" ;;
    esac
}
for dll in $PE_DLLS; do
    cp "$MULLION_BUILD_DIR/arm64x/src/$(srcdir "$dll")/$dll.dll" "$part/$PE64_DIR/"
    cp "$MULLION_BUILD_DIR/win32/src/$(srcdir "$dll")/$dll.dll" "$part/i386-windows/"
done
for dll in $PE64_ONLY_DLLS; do
    cp "$MULLION_BUILD_DIR/arm64x/src/$(srcdir "$dll")/$dll.dll" "$part/$PE64_DIR/"
done
cp "$MULLION_BUILD_DIR/arm64x/src/winemetal/unix/winemetal.so" "$part/$UNIX_DIR/"

# The checks of build-dxmt.sh: each 64-bit DLL ARM64X, each i386 one i386,
# each a Wine builtin, winemetal.so arm64 only. winemetal.so must also carry
# MULLION_RPATH, without which it does not load from the tree.
for dll in $PE_DLLS $PE64_ONLY_DLLS; do
    f="$part/$PE64_DIR/$dll.dll"
    if ! pe_is_arm64x "$f"; then
        echo "Error: $PE64_DIR/$dll.dll is not ARM64X (PE machine $(pe_machine "$f"))"
        exit 1
    fi
    head -c 128 "$f" | grep -qa "Wine builtin DLL" \
        || { echo "Error: $PE64_DIR/$dll.dll is not marked as a Wine builtin"; exit 1; }
done
# pe_export_views <file> <symbol>: print how many export tables of the PE
# image <file> name <symbol>, as in build-vkd3d-proton.sh: 2 when both halves
# of an ARM64X image export it.
pe_export_views() {
    "$MINGW_DIR/bin/llvm-readobj" --coff-exports "$1" | grep -cxE " *Name: $2" || true
}
# The entry points build-vkd3d-proton.sh checks in vkd3d-proton's D3D12, in
# both views: d3d12.dll's D3D12CreateDevice, which games call, and
# d3d12core.dll's D3D12GetInterface and D3D12SDKVersion, through which
# d3d12.dll finds it.
for dll in d3d12 d3d12core; do
    case $dll in
        d3d12) syms="D3D12CreateDevice" ;;
        d3d12core) syms="D3D12GetInterface D3D12SDKVersion" ;;
    esac
    for sym in $syms; do
        n=$(pe_export_views "$part/$PE64_DIR/$dll.dll" "$sym")
        if [ "$n" != 2 ]; then
            echo "Error: $PE64_DIR/$dll.dll exports $sym in $n of its 2 views"
            exit 1
        fi
    done
    echo "    $dll.dll exports $syms in both views"
done
for dll in $PE_DLLS; do
    f="$part/i386-windows/$dll.dll"
    [ "$(pe_machine "$f")" = 014c ] \
        || { echo "Error: i386-windows/$dll.dll has the PE machine $(pe_machine "$f"), not 014c"; exit 1; }
    head -c 128 "$f" | grep -qa "Wine builtin DLL" \
        || { echo "Error: i386-windows/$dll.dll is not marked as a Wine builtin"; exit 1; }
done
if [ "$(lipo -archs "$part/$UNIX_DIR/winemetal.so")" != arm64 ]; then
    echo "Error: $UNIX_DIR/winemetal.so is not an arm64-only Mach-O"
    exit 1
fi
if ! otool -l "$part/$UNIX_DIR/winemetal.so" | grep -qxE " +path $MULLION_RPATH \(offset [0-9]+\)"; then
    echo "Error: $UNIX_DIR/winemetal.so has no rpath $MULLION_RPATH"
    exit 1
fi
# The bundle signs nvngx.dll itself, and its certificate is the only one a
# prefix needs to trust for it (Step 4e of bundle-wine.sh), so dxgi.dll is
# built without Mullion's (-Dtrust_ngx_certificate=false), whose subject
# names "Mullion NGX".
for f in "$PE64_DIR/dxgi.dll" "i386-windows/dxgi.dll"; do
    if grep -qa "Mullion NGX" "$part/$f"; then
        echo "Error: $f carries Mullion's NGX certificate (does $MULLION_REF lack -Dtrust_ngx_certificate?)"
        exit 1
    fi
done
# The DLLs carry the describe output as their version string; checked here so
# the record and the build cannot disagree.
for f in "$PE64_DIR/d3d11.dll" "$PE64_DIR/d3d12core.dll" i386-windows/d3d11.dll; do
    if ! strings -a "$part/$f" | grep -xF "$MULLION_DESCRIBE" >/dev/null; then
        echo "Error: $f does not carry the version $MULLION_DESCRIBE"
        exit 1
    fi
done
stage_licenses "$MULLION_SRC" "$part/share/licenses/mullion" "$LICENSES"
stage_licenses "$DXMT_LLVM" "$part/share/licenses/mullion" "llvm.txt=LICENSE.TXT"
echo "    licences: $(cd "$part/share/licenses/mullion" && echo *)"
echo "$MULLION_DESCRIBE" > "$part/DESCRIBE"
echo "$WINE_COMMIT" > "$part/WINE_COMMIT"
mullion_key "$MULLION_COMMIT" > "$part/KEY"
# Written last, so a staged directory without it is an incomplete one.
echo "$MULLION_COMMIT" > "$part/COMMIT"
remove_tree "$MULLION_DIST"
mv "$part" "$MULLION_DIST"
echo "==> Mullion $MULLION_DESCRIBE staged."
