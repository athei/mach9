# shellcheck shell=bash
# The Info.plist of the loader app. build-wine.sh writes it
# (write_loader_info_plist) and configures Wine with it, and make copies it
# into wine.app as Contents/Info.plist and embeds it in the loader's
# __TEXT,__info_plist section, so a process that runs the loader outside
# wine.app has the same Info.plist. bundle-wine.sh signs wine.app with the
# identifier it names, which the provisioning profile in LOADER_PROFILE
# grants (loader_bundle_id). Both source this file after profile.sh. No
# dist's KEY hashes it.

# loader_bundle_id <profile>: print the bundle identifier the provisioning
# profile grants, its application identifier without the team prefix. On a
# profile that is not signed, names no team or application identifier, or
# whose application identifier does not start with its team, print an error
# on stderr and return 1.
loader_bundle_id() {
    local plist team appid status=1
    plist=$(mktemp)
    if ! security cms -D -i "$1" > "$plist" 2>/dev/null; then
        echo "Error: $1 is not a signed provisioning profile" >&2
    elif ! team=$(/usr/libexec/PlistBuddy -c 'Print :TeamIdentifier:0' "$plist" 2>/dev/null) \
        || [ -z "$team" ]; then
        echo "Error: the provisioning profile names no TeamIdentifier" >&2
    elif ! appid=$(/usr/libexec/PlistBuddy -c 'Print :Entitlements:com.apple.application-identifier' \
            "$plist" 2>/dev/null); then
        echo "Error: the provisioning profile grants no com.apple.application-identifier" >&2
    elif [ "${appid#"$team".}" = "$appid" ]; then
        echo "Error: the application identifier $appid does not start with the team $team" >&2
    else
        echo "${appid#"$team".}"
        status=0
    fi
    rm -f "$plist"
    return "$status"
}

# loader_short_version <wine version>: print wine.app's
# CFBundleShortVersionString for a `wine --version` string: the string
# without its "wine-", such as 11.21-56-g<commit> (56 commits on top of
# wine-11.21), or nothing for an empty one. macOS shows it with the
# CFBundleVersion, in a crash report for example. Sparkle reads neither key
# of wine.app, only Mach9.app's, and macOS keeps the loader's privacy grants
# (the microphone) by its identifier and signature, so a new version with
# every build changes no update and no grant.
loader_short_version() {
    if [ -n "$1" ]; then
        echo "${1#wine-}"
    fi
}

# loader_bundle_version <wine version>: print wine.app's CFBundleVersion for
# a `wine --version` string: its first three fields that are whole numbers,
# split at . and -, joined by dots, since a CFBundleVersion is one to three
# such numbers. 11.21-56-g<commit> gives 11.21.56, a release 11.21, and a
# release candidate 11.0-rc2 gives 11.0. Nothing when there is none.
loader_bundle_version() {
    echo "$1" | tr '.-' '\n' | grep -xE '[0-9]+' | head -n 3 | paste -sd . -
}

# wine_src_version: print the `wine --version` string a build of WINE_SRC
# gets, the way Wine's make writes it into dlls/ntdll/unix/version.c: `git
# describe` with GIT_DIR at the source's .git, or wine-<version> when that
# fails.
wine_src_version() {
    GIT_DIR="$WINE_SRC/.git" git describe HEAD 2>/dev/null \
        || echo "wine-$(sed -n "s/^PACKAGE_VERSION='\(.*\)'\$/\1/p" "$WINE_SRC/configure")"
}

# write_loader_info_plist <file>: write the loader app's Info.plist to
# <file>, or exit with an error. The file is replaced only when its content
# changes, since make links the loader again whenever it is newer.
#
# Named Mach9, the launcher that runs this Wine: macOS shows the running
# executable's bundle in the app menu. The process the launcher execs runs
# from bin/wine, outside wine.app, and stays on the record of the app that
# started it. The processes ntdll starts run from
# wine.app/Contents/MacOS/wine, such as a game a Windows launcher or Steam
# starts; for them the category and the Game Mode keys, which match Mach9's
# own Info.plist, give Game Mode. The version keys name the Wine the build
# makes (wine_src_version); check_loader_app in bundle-wine.sh compares them
# with what the signed loader prints.
write_loader_info_plist() {
    local bundle_id wine_version short_version bundle_version
    bundle_id=$(loader_bundle_id "$LOADER_PROFILE") || exit 1
    wine_version=$(wine_src_version)
    short_version=$(loader_short_version "$wine_version")
    bundle_version=$(loader_bundle_version "$wine_version")
    if [ -z "$short_version" ] || [ -z "$bundle_version" ]; then
        echo "Error: $WINE_SRC gives no Wine version for the loader's Info.plist ('$wine_version')"
        exit 1
    fi
    cat > "$1.new" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleExecutable</key>
    <string>wine</string>
    <key>CFBundleIdentifier</key>
    <string>$bundle_id</string>
    <key>CFBundleName</key>
    <string>Mach9</string>
    <key>CFBundleDisplayName</key>
    <string>Mach9</string>
    <key>LSApplicationCategoryType</key>
    <string>public.app-category.games</string>
    <key>LSSupportsGameMode</key>
    <true/>
    <key>GCSupportsGameMode</key>
    <true/>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>$short_version</string>
    <key>CFBundleVersion</key>
    <string>$bundle_version</string>
    <key>LSMinimumSystemVersion</key>
    <string>$MACOS_FLOOR</string>
    <key>NSPrincipalClass</key>
    <string>WineApplication</string>
    <key>LSUIElement</key>
    <true/>
    <key>NSMicrophoneUsageDescription</key>
    <string>A Windows program running in Wine wants to record audio from the microphone.</string>
</dict>
</plist>
EOF
    if cmp -s "$1.new" "$1"; then
        rm -f "$1.new"
    else
        mv "$1.new" "$1"
    fi
}
