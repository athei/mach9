# shellcheck shell=bash
# The LLVM 15 static libraries the winemetal.so of DXMT and of Mullion link
# (build-dxmt.sh, build-mullion.sh), in DXMT_LLVM. Each script sources this
# after profile.sh and redist.env and hashes it into its KEY, and calls
# ensure_llvm15 only when its dist is not current, so neither builds LLVM
# for nothing.

# ensure_llvm15: build the libraries into DXMT_LLVM unless it holds a build
# of the pinned commit, and fetch LLVM's licence into it if it has none.
# The trees it builds in are DXMT_BUILD_DIR's, whichever script calls it;
# it claims them only when it has something to do, so a current DXMT_LLVM
# is only read.
ensure_llvm15() {
    # Only the libraries airconv links: no targets, no tools. The libc++ define
    # and the other options are Hadron's, which builds LLVM 15 with the same
    # SDK; zstd is off so the result needs nothing from Homebrew. DXMT_LLVM/COMMIT
    # records the commit they were built from; libraries from another one (a
    # bumped pin), or none, are rebuilt.
    if [ "$(cat "$DXMT_LLVM/COMMIT" 2>/dev/null)" != "$LLVM15_GIT_COMMIT" ]; then
        echo "==> Building LLVM 15 static libraries into $DXMT_LLVM..."
        claim_tree "$DXMT_BUILD_DIR" dxmt
        claim_tree "$DXMT_LLVM" dxmt-llvm
        remove_tree "$DXMT_LLVM" "$DXMT_BUILD_DIR/llvm-build"
        pinned_clone "$LLVM15_GIT_URL" "$LLVM15_GIT_TAG" "$LLVM15_GIT_COMMIT" "$DXMT_BUILD_DIR/llvm-project"
        cmake -S "$DXMT_BUILD_DIR/llvm-project/llvm" -B "$DXMT_BUILD_DIR/llvm-build" -G Ninja \
            -DCMAKE_C_COMPILER=/usr/bin/clang -DCMAKE_CXX_COMPILER=/usr/bin/clang++ \
            -DCMAKE_INSTALL_PREFIX="$DXMT_LLVM" \
            -DCMAKE_OSX_ARCHITECTURES=arm64 \
            -DCMAKE_OSX_DEPLOYMENT_TARGET="$MACOS_FLOOR" \
            -DLLVM_HOST_TRIPLE=arm64-apple-darwin \
            -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_CXX_FLAGS="-D_LIBCPP_KEEP_TRANSITIVE_INCLUDES_LLVM23" \
            -DLLVM_ENABLE_ASSERTIONS=On \
            -DLLVM_ENABLE_ZSTD=Off \
            -DLLVM_TARGETS_TO_BUILD="" \
            -DLLVM_BUILD_TOOLS=Off \
            -DLLVM_INCLUDE_BENCHMARKS=Off \
            -DLLVM_INCLUDE_TESTS=Off \
            -DLLVM_INCLUDE_EXAMPLES=Off \
            -DLLVM_VERSION_PRINTER_SHOW_HOST_TARGET_INFO=Off >/dev/null
        cmake --build "$DXMT_BUILD_DIR/llvm-build"
        # Installed next to DXMT_LLVM and renamed into place, so an interrupted
        # install never leaves a DXMT_LLVM behind.
        claim_tree "$DXMT_LLVM.part" dxmt-llvm 1
        cmake --install "$DXMT_BUILD_DIR/llvm-build" --prefix "$DXMT_LLVM.part" >/dev/null
        stage_licenses "$DXMT_BUILD_DIR/llvm-project" "$DXMT_LLVM.part" "LICENSE.TXT=llvm/LICENSE.TXT"
        echo "$LLVM15_GIT_COMMIT" > "$DXMT_LLVM.part/COMMIT"
        mv "$DXMT_LLVM.part" "$DXMT_LLVM"
        # The source and build trees are large and no longer needed.
        remove_tree "$DXMT_BUILD_DIR/llvm-build" "$DXMT_BUILD_DIR/llvm-project"
    fi
    # LLVM's licence, which the build above keeps in DXMT_LLVM. Libraries built
    # before this script kept it have none; for them the pinned commit's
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
