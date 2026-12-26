# shellcheck shell=bash
# The LLVM static libraries that the shader compilers of DXMT and Mullion
# link into their winemetal.so: LLVM 15 in DXMT_LLVM for DXMT
# (build-dxmt.sh), LLVM 23 in MULLION_LLVM for Mullion (build-mullion.sh,
# build-mullion-tests.sh), and the compiler of Mullion's macOS code. Each
# script sources this after profile.sh and redist.env and hashes it into
# its KEY, and calls ensure_llvm15 or ensure_llvm23 only when its dist is
# not current, so none builds LLVM for nothing. Nothing locks these trees:
# never run two of the scripts side by side while the LLVM both link is
# missing.

# ensure_llvm15: build LLVM 15 into DXMT_LLVM unless it holds a build of the
# pinned commit, and fetch LLVM's licence into it if it has none. The
# libc++ define is Hadron's, which builds LLVM 15 with the same SDK.
ensure_llvm15() {
    build_llvm dxmt "$DXMT_BUILD_DIR" "$DXMT_LLVM" install_llvm15 \
        "$LLVM15_GIT_URL" "$LLVM15_GIT_TAG" "$LLVM15_GIT_COMMIT" \
        -DCMAKE_CXX_FLAGS="-D_LIBCPP_KEEP_TRANSITIVE_INCLUDES_LLVM23"
    # LLVM's licence, which build_llvm keeps in DXMT_LLVM. Libraries built
    # before it did have none; for them the pinned commit's
    # llvm/LICENSE.TXT is fetched alone, from a clone that holds only the commit
    # and fetches the trees and the file it reads on demand, so they need no
    # rebuild.
    if [ ! -s "$DXMT_LLVM/LICENSE.TXT" ]; then
        echo "==> LLVM 15's licence into $DXMT_LLVM..."
        claim_tree "$DXMT_BUILD_DIR" dxmt
        claim_tree "$DXMT_LLVM" dxmt-llvm
        remove_tree "$DXMT_BUILD_DIR/llvm-license"
        GIT_TERMINAL_PROMPT=0 git -c advice.detachedHead=false clone --quiet --depth 1 --filter=tree:0 \
            --no-checkout --branch "$LLVM15_GIT_TAG" "$LLVM15_GIT_URL" "$DXMT_BUILD_DIR/llvm-license"
        if [ "$(git -C "$DXMT_BUILD_DIR/llvm-license" rev-parse HEAD)" != "$LLVM15_GIT_COMMIT" ]; then
            echo "Error: $LLVM15_GIT_URL $LLVM15_GIT_TAG is not at $LLVM15_GIT_COMMIT, which redist.env pins"
            exit 1
        fi
        GIT_TERMINAL_PROMPT=0 git -C "$DXMT_BUILD_DIR/llvm-license" show "$LLVM15_GIT_COMMIT:llvm/LICENSE.TXT" \
            > "$DXMT_LLVM/LICENSE.TXT.part"
        mv "$DXMT_LLVM/LICENSE.TXT.part" "$DXMT_LLVM/LICENSE.TXT"
        remove_tree "$DXMT_BUILD_DIR/llvm-license"
    fi
}

# ensure_llvm23: build LLVM 23 into MULLION_LLVM unless it holds a build of
# the pinned commit without assertions. With them its reader ends a program
# whose DXIL has an i1 true written as 1, as Mesa's compiler writes it and
# Godot ships it; without them it keeps the low bits, as LLVM 15 does.
ensure_llvm23() {
    build_llvm mullion "$MULLION_BUILD_DIR" "$MULLION_LLVM" install_llvm23 \
        "$LLVM23_GIT_URL" "$LLVM23_GIT_TAG" "$LLVM23_GIT_COMMIT" \
        -DLLVM_ENABLE_ASSERTIONS=Off
}

# build_llvm <component> <build-dir> <prefix> <install-function> <url> <tag>
# <commit> [<cmake option>...]: build the LLVM at <commit> into <prefix>
# unless its COMMIT file says it holds that one, so a bumped pin rebuilds
# it. The file also says when the build has no assertions, which are on
# unless an option turns them off. The source and build trees lie in
# <build-dir>, the tree <component>, and are claimed only when there is
# something to build, so a current <prefix> is only read. Only the libraries
# airconv links: no targets, no tools. zstd is off so the result needs
# nothing from Homebrew.
build_llvm() {
    local component="$1" dir="$2" prefix="$3" install="$4" url="$5" tag="$6" commit="$7"
    shift 7
    local built="$commit"
    case " $* " in *" -DLLVM_ENABLE_ASSERTIONS=Off "*) built="$commit without assertions" ;; esac
    [ "$(cat "$prefix/COMMIT" 2>/dev/null)" != "$built" ] || return 0
    echo "==> Building the static libraries of LLVM $tag into $prefix..."
    claim_tree "$dir" "$component"
    claim_tree "$prefix" "$component-llvm"
    remove_tree "$prefix" "$dir/llvm-build"
    pinned_clone "$url" "$tag" "$commit" "$dir/llvm-project"
    cmake -S "$dir/llvm-project/llvm" -B "$dir/llvm-build" -G Ninja \
        -DCMAKE_C_COMPILER=/usr/bin/clang -DCMAKE_CXX_COMPILER=/usr/bin/clang++ \
        -DCMAKE_INSTALL_PREFIX="$prefix" \
        -DCMAKE_OSX_ARCHITECTURES=arm64 \
        -DCMAKE_OSX_DEPLOYMENT_TARGET="$MACOS_FLOOR" \
        -DLLVM_HOST_TRIPLE=arm64-apple-darwin \
        -DCMAKE_BUILD_TYPE=Release \
        -DLLVM_ENABLE_ASSERTIONS=On \
        -DLLVM_ENABLE_ZSTD=Off \
        -DLLVM_TARGETS_TO_BUILD="" \
        -DLLVM_BUILD_TOOLS=Off \
        -DLLVM_INCLUDE_BENCHMARKS=Off \
        -DLLVM_INCLUDE_TESTS=Off \
        -DLLVM_INCLUDE_EXAMPLES=Off \
        -DLLVM_VERSION_PRINTER_SHOW_HOST_TARGET_INFO=Off "$@" >/dev/null
    # Installed next to <prefix> and renamed into place, so an interrupted
    # install never leaves a <prefix> behind.
    claim_tree "$prefix.part" "$component-llvm" 1
    "$install" "$dir/llvm-build" "$prefix.part"
    stage_licenses "$dir/llvm-project" "$prefix.part" "LICENSE.TXT=llvm/LICENSE.TXT"
    echo "$built" > "$prefix.part/COMMIT"
    mv "$prefix.part" "$prefix"
    # The source and build trees are large and no longer needed.
    remove_tree "$dir/llvm-build" "$dir/llvm-project"
}

# install_llvm15 <build> <prefix>: build and install every library.
install_llvm15() {
    cmake --build "$1"
    cmake --install "$1" --prefix "$2" >/dev/null
}

# install_llvm23 <build> <prefix>: build and install what Mullion's
# src/airconv/darwin/meson.build asks llvm-config for, and llvm-config,
# which LLVM installs only with its other tools.
install_llvm23() {
    cmake --build "$1" --target llvm-config llvm-headers \
        LLVMBitWriter LLVMPasses LLVMIRReader LLVMBitReader
    cmake --install "$1" --component llvm-headers --prefix "$2" >/dev/null
    mkdir -p "$2/bin" "$2/lib"
    cp "$1/bin/llvm-config" "$2/bin/"
    cp "$1"/lib/libLLVM*.a "$2/lib/"
    # Fails when a library it names is not there.
    "$2/bin/llvm-config" --link-static --libfiles bitwriter passes irreader bitreader >/dev/null
}

# native_clang23: export CC_FOR_BUILD and CXX_FOR_BUILD, the compilers meson
# takes for Mullion's macOS code, and set NATIVE_RT, a library every link of
# that code needs. Mullion's meson.build wants Clang 23 there too, which
# Xcode does not have; llvm-mingw's, which compiles the DLLs, compiles for
# macOS as well, with Xcode's SDK and its libc++. It comes without the
# compiler runtime for macOS that @available calls, so NATIVE_RT is Xcode's.
# Exits when MINGW_DIR holds another Clang, so call it before ensure_llvm23,
# which builds for minutes.
native_clang23() {
    local sdk version
    version=$("$MINGW_DIR/bin/clang" -dumpversion) || version=""
    if [ "${version%%.*}" != 23 ]; then
        echo "Error: $MINGW_DIR/bin/clang is Clang ${version:-unknown}, and Mullion builds only with Clang 23."
        echo "Set MINGW_DIR to an llvm-mingw with Clang 23, such as release $LLVM_MINGW_VERSION, which redist.env pins."
        exit 1
    fi
    sdk=$(xcrun --sdk macosx --show-sdk-path)
    export CC_FOR_BUILD="$MINGW_DIR/bin/clang -isysroot $sdk"
    export CXX_FOR_BUILD="$MINGW_DIR/bin/clang++ -isysroot $sdk"
    NATIVE_RT="$(/usr/bin/clang --print-resource-dir)/lib/darwin/libclang_rt.osx.a"
    if [ ! -f "$NATIVE_RT" ]; then
        echo "Error: Xcode's clang has no $NATIVE_RT"
        exit 1
    fi
}
