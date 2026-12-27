# shellcheck shell=bash
# The patches of vkd3d-proton's submodules, for build-vkd3d-proton.sh, which
# applies them, and bundle-wine.sh, which checks what a dist was built with.
# Source it after profile.sh.

# vkd3d_proton_patches: print a line for each patch in
# pins/vkd3d-proton-patches, "<SHA-256>  <path in this repository>".
vkd3d_proton_patches() {
    local p
    for p in "$PINS_DIR"/vkd3d-proton-patches/*/*.patch; do
        [ -f "$p" ] || continue
        echo "$(shasum -a 256 < "$p" | cut -d' ' -f1)  ${p#"$REPO_DIR"/}"
    done
}
