#!/bin/bash
# tps-demo.sh <bundle> <prefix> <editor> <template> <demo> <out>: export
# Godot's Third Person Shooter demo with the camera run of tps-demo.gd as a
# release build, the program that docs/maintenance.md measures. <out> must not
# exist and gets tps-demo.exe and tps-demo.pck.
#
# - <editor> and <template> are Godot's Windows download and the file
#   windows_release_x86_64.exe of its export templates, of the same version.
#   The editor has debug checks that a game does not have, and a release build
#   takes no --script, so the camera run has to be a part of the project.
# - <demo> is a checkout of github.com/godotengine/tps-demo. It stays as it is:
#   the export works on a copy, which goes away at the end.
# - The editor runs without a window, in <prefix>, which has to exist and must
#   not be in use.
# - The export draws with D3D12 or not at all: started with another driver it ends
#   with an error, and without D3D12 it shows a message until it is stopped. It
#   asks for no HDR output, unlike the demo.
#
# The exit status is 0, 1 when the export fails, or 2 for wrong arguments.
set -eo pipefail

if [ $# -ne 6 ]; then
    echo "Usage: $0 <bundle> <prefix> <editor> <template> <demo> <out>"
    exit 2
fi
bench="$(cd "$(dirname "$0")" && pwd)"
for f in "$1/bin/wine" "$2/system.reg" "$3" "$4" "$5/project.godot"; do
    if [ ! -e "$f" ]; then
        echo "Error: $f is missing"
        exit 2
    fi
done
if [ -e "$6" ]; then
    echo "Error: $6 is there already"
    exit 2
fi
wine="$(cd "$1" && pwd)"
prefix="$(cd "$2" && pwd)"
editor="$(cd "$(dirname "$3")" && pwd)/$(basename "$3")"
template="$(cd "$(dirname "$4")" && pwd)/$(basename "$4")"
# free_prefix: whether no session uses the prefix. wineserver -w waits for one
# to end; the seconds cover one that is just ending.
free_prefix() {
    perl -e 'alarm shift; exec @ARGV' 10 env WINEPREFIX="$prefix" "$wine/bin/wineserver" -w
}
if ! free_prefix 2>/dev/null; then
    echo "Error: $prefix is in use"
    exit 2
fi
mkdir -p "$6"
out="$(cd "$6" && pwd)"
project="$out/project"
end() {
    env WINEPREFIX="$prefix" "$wine/bin/wineserver" -k 2>/dev/null || true
    env WINEPREFIX="$prefix" "$wine/bin/wineserver" -w
    rm -rf "$project"
}
trap end EXIT

cp -cR "$5" "$project"
cp "$bench/tps-demo.gd" "$project/"
# The demo's own first scene opens its menu.
cat > "$project/tps-demo.tscn" <<'EOF'
[gd_scene format=3]

[node name="Empty" type="Node"]
EOF
cat >> "$project/project.godot" <<'EOF'

[application]

run/main_loop_type="TpsDemo"
run/main_scene="res://tps-demo.tscn"

[display]

window/hdr/request_hdr_output=false

[rendering]

rendering_device/fallback_to_vulkan=false
rendering_device/fallback_to_opengl3=false
EOF
cat > "$project/export_presets.cfg" <<EOF
[preset.0]

name="Windows"
platform="Windows Desktop"
runnable=true
export_filter="all_resources"
include_filter=""
exclude_filter=""
export_path=""

[preset.0.options]

custom_template/release="Z:$template"
debug/export_console_wrapper=0
binary_format/architecture="x86_64"
binary_format/embed_pck=false
texture_format/s3tc_bptc=true
texture_format/etc2_astc=false
application/modify_resources=false
EOF

godot() {
    env WINEPREFIX="$prefix" WINEDEBUG=-all "$wine/bin/wine" "$editor" --headless --path "Z:$project" "$@"
}
# The first import registers the class of tps-demo.gd.
godot --import || exit 1
godot --export-release Windows "Z:$out/tps-demo.exe" || exit 1
for f in "$out/tps-demo.exe" "$out/tps-demo.pck"; do
    if [ ! -s "$f" ]; then
        echo "Error: the export wrote no $f"
        exit 1
    fi
done
if ! cmp -s "$template" "$out/tps-demo.exe"; then
    echo "Error: $out/tps-demo.exe is not the release template"
    exit 1
fi
