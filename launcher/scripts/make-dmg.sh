#!/usr/bin/env bash
#
# Package a macOS .app bundle into a compressed, drag-to-install DMG.
#
# Usage:
#   launcher/scripts/make-dmg.sh [--lzma] [--out <file.dmg>] <path/to/App.app>
#
# The volume is named after the app and its CFBundleShortVersionString, which
# version.sh --stamp writes, and the window background, rendered for each
# build by generate-dmg-background.swift, shows that version too.
#
# The volume is APFS and the image is compressed with LZFSE (hdiutil format
# ULFO): good ratio, very fast decompression, and the pair Sparkle recommends
# for update archives, since it mounts and extracts the bundle from this same
# image. Pass --lzma for LZMA (ULMO), which compresses smaller but decompresses
# slower. Both need macOS 10.13+ for APFS, far below what the app itself
# needs (LSMinimumSystemVersion in the app's Info.plist).
#
# Only stock macOS tools are used (hdiutil, osascript, ditto, PlistBuddy,
# lsof, sudo -n when it needs no password), plus swift, which comes with
# Xcode or the Command Line Tools.

set -euo pipefail

# Finder window geometry. Must stay in sync with the artwork produced by
# generate-dmg-background.swift (660x400 pt canvas).
WINDOW_W=660
WINDOW_H=400
TITLEBAR_H=28
ICON_SIZE=128
APP_POS_X=165
APP_POS_Y=200
APPLICATIONS_POS_X=495
APPLICATIONS_POS_Y=200

source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

require_macos "hdiutil, Finder"

FORMAT=ULFO
OUT=""
APP=""

while [[ $# -gt 0 ]]; do
  case "$1" in
    --lzma) FORMAT=ULMO; shift ;;
    --out) OUT="${2:?--out needs a path}"; shift 2 ;;
    -h|--help) usage 0 ;;
    -*) die "unknown option: $1" ;;
    *)
      [[ -z "$APP" ]] || die "unexpected extra argument: $1"
      APP="$1"; shift ;;
  esac
done

[[ -n "$APP" ]] || usage
[[ -d "$APP" ]] || die "not an app bundle: $APP"
[[ -f "$APP/Contents/Info.plist" ]] || die "missing Contents/Info.plist in: $APP"
# Without Xcode or the Command Line Tools, /usr/bin/swift is a stub that
# opens an install dialog instead of running.
xcrun -f swift >/dev/null 2>&1 || die "swift not found; install Xcode or the Command Line Tools"

APP_BASENAME="$(basename "$APP")"
APP_NAME="$($PLIST -c 'Print :CFBundleDisplayName' "$APP/Contents/Info.plist" 2>/dev/null \
  || $PLIST -c 'Print :CFBundleName' "$APP/Contents/Info.plist" 2>/dev/null \
  || basename "$APP_BASENAME" .app)"
VERSION="$($PLIST -c 'Print :CFBundleShortVersionString' "$APP/Contents/Info.plist" 2>/dev/null || true)"
[[ -n "$VERSION" ]] || die "no CFBundleShortVersionString in $APP/Contents/Info.plist (stamp the bundle with version.sh --stamp)"
[[ -n "$OUT" ]] || OUT="$(dirname "$APP")/$APP_NAME.dmg"

TMP_DIR="$(mktemp -d -t make-dmg)"
STAGING="$TMP_DIR/staging"
RW_DMG="$TMP_DIR/rw.dmg"
MOUNT_DIR=""
# The image's disk, /dev/diskN, while it is attached. Every detach names the
# disk rather than the mount point: a detach can unmount the volume and then
# fail to eject the disk with "Resource busy", and a detach of the mount
# point that is gone then fails with "No such file or directory".
DISK=""

cleanup() {
  if [[ -n "$DISK" ]]; then
    hdiutil detach "$DISK" -force >/dev/null 2>&1 || true
  fi
  rm -rf "$TMP_DIR"
}
trap cleanup EXIT

# Run the command after the first two arguments until it succeeds, up to $1
# attempts, with a growing pause between them, 1 s doubling up to 8 s. The
# attempts are counted rather than timed, since one attempt can take 20 s on
# a hosted runner. The output of each failed attempt goes to the log as "$2
# attempt <n> failed". Returns 1 when no attempt succeeded.
RETRY_OUT="$TMP_DIR/retry.out"
retry() {
  local attempts="$1" what="$2" start=$SECONDS delay=1 attempt=0
  shift 2
  while :; do
    attempt=$((attempt + 1))
    if "$@" >"$RETRY_OUT" 2>&1; then
      return 0
    fi
    echo "    $what attempt $attempt failed after $((SECONDS - start)) s:"
    sed 's/^/      /' "$RETRY_OUT"
    if (( attempt >= attempts )); then
      return 1
    fi
    sleep "$delay"
    if (( delay < 8 )); then
      delay=$((delay * 2))
    fi
  done
}

echo "==> Staging $APP_BASENAME"
mkdir -p "$STAGING/.background"
ditto "$APP" "$STAGING/$APP_BASENAME"
ln -s /Applications "$STAGING/Applications"
# Keeps Spotlight off the volume, so mds holds no file on it open when it is
# detached below, nor on a Mac that mounts the DMG.
touch "$STAGING/.metadata_never_index"

echo "==> Rendering background for version $VERSION"
swift "$LAUNCHER_DIR/scripts/generate-dmg-background.swift" \
  "$STAGING/.background/background.png" "$VERSION"

# hdiutil create -srcfolder attaches a temporary volume, copies the folder
# onto it and detaches it, and that detach can fail with "Resource busy"
# while another process still has the new volume open. The create gets
# CREATE_ATTEMPTS attempts, 23 s of pauses between them, -ov replacing what
# a failed attempt left. After a failed attempt, the log also gets what
# hdiutil info lists, to show which images were attached then.
CREATE_ATTEMPTS=6
create_image() {
  local status=0
  hdiutil create -srcfolder "$STAGING" -volname "$APP_NAME $VERSION" \
    -fs APFS -format UDRW -ov "$RW_DMG" || status=$?
  if (( status != 0 )); then
    echo "hdiutil info after the failed create:"
    hdiutil info || true
  fi
  return "$status"
}
echo "==> Creating writable image"
retry "$CREATE_ATTEMPTS" create create_image || die "could not create $RW_DMG"

echo "==> Mounting"
ATTACH_PLIST="$(hdiutil attach -readwrite -noverify -noautoopen -plist "$RW_DMG")"
# The plist lists the image's whole disk, its partition, the APFS container
# that macOS synthesizes on it and the container's volume, in no fixed
# order. The image's disk is the whole disk (/dev/diskN, no slice) that is
# not the container, whose content-hint is the APFS container type
# EF57347C-0000-11AA-AA11-00306543ECAC.
DISK="$(printf '%s' "$ATTACH_PLIST" | awk '
  /<key>content-hint<\/key>/ { getline; hint = $0 }
  /<key>dev-entry<\/key>/ { getline; dev = $0 }
  /<\/dict>/ {
    sub(/.*<string>/, "", dev); sub(/<\/string>.*/, "", dev)
    if (!found && dev ~ /^\/dev\/disk[0-9]+$/ \
        && hint !~ /EF57347C-0000-11AA-AA11-00306543ECAC/) {
      print dev
      found = 1
    }
    hint = ""; dev = ""
  }
')"
[[ "$DISK" =~ ^/dev/disk[0-9]+$ ]] || die "could not determine the image's disk"
MOUNT_DIR="$(printf '%s' "$ATTACH_PLIST" \
  | grep -A1 '<key>mount-point</key>' \
  | sed -n 's:.*<string>\(.*\)</string>.*:\1:p' \
  | head -1)"
[[ -d "$MOUNT_DIR" ]] || die "could not determine mount point"
# Finder addresses the volume by name; use the actual mount-point basename in
# case the volume name was deduplicated (e.g. "App 1" when "App" was mounted).
VOLUME_NAME="$(basename "$MOUNT_DIR")"

echo "==> Styling Finder window"
osascript <<EOF
tell application "Finder"
  tell disk "$VOLUME_NAME"
    open
    set current view of container window to icon view
    set toolbar visible of container window to false
    set statusbar visible of container window to false
    set the bounds of container window to {400, 200, $((400 + WINDOW_W)), $((200 + WINDOW_H + TITLEBAR_H))}
    set viewOptions to the icon view options of container window
    set arrangement of viewOptions to not arranged
    set icon size of viewOptions to $ICON_SIZE
    set background picture of viewOptions to file ".background:background.png"
    set position of item "$APP_BASENAME" of container window to {$APP_POS_X, $APP_POS_Y}
    set position of item "Applications" of container window to {$APPLICATIONS_POS_X, $APPLICATIONS_POS_Y}
    -- Finder sometimes ignores the first bounds change while the window is
    -- still settling; set it again after layout so the saved size is right.
    delay 1
    set the bounds of container window to {400, 200, $((400 + WINDOW_W)), $((200 + WINDOW_H + TITLEBAR_H))}
    update without registering applications
    delay 1
    close
  end tell
end tell
EOF

sync

# The volume can stay busy for a while after the styling, so the detach gets
# DETACH_ATTEMPTS attempts, 31 s of pauses between them. When none succeeds,
# the log gets what lsof sees open on the volume while it is still mounted,
# and a forced detach is the last attempt.
DETACH_ATTEMPTS=7
DETACH_ERR="$TMP_DIR/detach.err"
echo "==> Unmounting"
if retry "$DETACH_ATTEMPTS" detach hdiutil detach "$DISK"; then
  DISK=""
fi
if [[ -n "$DISK" ]]; then
  if [[ -d "$MOUNT_DIR" ]]; then
    # Without root, lsof sees only the processes of the user that runs it,
    # not those of root such as mds, fseventsd or diskarbitrationd. It runs
    # as root when sudo needs no password, as on the hosted runners. lsof
    # exits 1 when it finds no open file.
    OPEN_FILES="$TMP_DIR/open-files"
    if sudo -n true 2>/dev/null; then
      LSOF=(sudo -n lsof)
      LSOF_AS="as root"
    else
      LSOF=(lsof)
      LSOF_AS="as $(id -un), which sees only that user's processes"
    fi
    # The output file is the invoking user's, so the redirect stays outside
    # sudo.
    "${LSOF[@]}" +D "$MOUNT_DIR" >"$OPEN_FILES" 2>&1 || true
    echo "    open files on $MOUNT_DIR (lsof +D $LSOF_AS):"
    if [[ -s "$OPEN_FILES" ]]; then
      sed 's/^/      /' "$OPEN_FILES"
    else
      echo "      none"
    fi
  else
    echo "    $MOUNT_DIR is no longer mounted, but $DISK is still attached"
  fi
  if ! hdiutil detach "$DISK" -force >"$DETACH_ERR" 2>&1; then
    echo "    forced detach failed:"
    sed 's/^/      /' "$DETACH_ERR"
    die "could not detach $DISK ($MOUNT_DIR)"
  fi
  DISK=""
fi

echo "==> Compressing ($FORMAT)"
hdiutil convert "$RW_DMG" -format "$FORMAT" -ov -quiet -o "$OUT"
hdiutil verify -quiet "$OUT"

APP_BYTES="$(du -sk "$APP" | cut -f1)"
DMG_BYTES="$(du -sk "$OUT" | cut -f1)"
echo "==> Done: $OUT"
echo "    app:  $((APP_BYTES / 1024)) MiB, dmg: $((DMG_BYTES / 1024)) MiB ($((DMG_BYTES * 100 / APP_BYTES))% of original)"
