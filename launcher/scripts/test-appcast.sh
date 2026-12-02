#!/usr/bin/env bash
#
# Test appcast.sh on releases that raise, keep and lower
# LSMinimumSystemVersion, offline, with a throwaway EdDSA key and small
# stand-in apps.
#
# Usage:
#   launcher/scripts/test-appcast.sh [--keep <dir>]
#
# It packs apps named after launcher/app/Info.plist into DMGs: 0.0.1 and
# 0.0.2 for macOS 26.4, and the workspace version for 27.0, 26.4 and 26.0.
# The appcast of the latest release lists 0.0.1 and 0.0.2, with the delta
# from 0.0.1 into 0.0.2; the test makes it with generate_appcast and
# appcast-tool the way appcast.sh does. Then it runs appcast.sh through
# APPCAST_URL, APPCAST_ARCHIVES and APPCAST_INFO_PLIST and checks that
#   - --preflight accepts each of the three minimums, and refuses an
#     Info.plist without LSMinimumSystemVersion or with one that is not a
#     dotted version;
#   - for each of the three, and for the raised one with a single delta,
#     the run succeeds;
#   - every item of the earlier appcast is in the new one byte for byte, so
#     a Mac below a raised minimum keeps 0.0.2, and its delta, as its newest
#     update;
#   - the new release's item has its minimum and the deltas from 0.0.1 and
#     0.0.2, or from 0.0.2 alone with a single delta;
#   - its DMG, its deltas and appcast.xml are all that is in the release
#     directory, so no delta into an earlier release is left;
#   - the run refuses a DMG built for another minimum than Info.plist's.
#
# The key is 32 random bytes in base64, the format generate_keys exports,
# made for this run in a file in its temporary directory. appcast.sh gets
# it as SPARKLE_ED_KEY, as in CI, and every Sparkle tool reads it on stdin
# (--ed-key-file -), so none reads or writes the keychain. Nothing is
# downloaded, and gh is not used.
#
# generate_appcast caches every DMG it unpacks in
# ~/Library/Caches/Sparkle_generate_appcast; the test deletes that cache at
# the end when it did not exist before.
#
# --keep <dir> copies the earlier and the new appcast and the log of every
# appcast.sh run into <dir>.
#
# Needs the Xcode command line tools (swiftc, codesign), hdiutil, cargo and
# jq (the workspace version, lib.sh), and the Sparkle tools from
# fetch-sparkle.sh.

set -euo pipefail

source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

KEEP=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --keep) KEEP="${2:?--keep needs a directory}"; shift 2 ;;
    -h|--help) usage 0 ;;
    *) usage ;;
  esac
done

require_macos
for tool in generate_appcast sign_update; do
  [[ -x "$SPARKLE_BIN/$tool" ]] || die "no $tool in $SPARKLE_BIN; run fetch-sparkle.sh"
done

APPCAST_SH="$LAUNCHER_DIR/scripts/appcast.sh"
APP_NAME="$($PLIST -c 'Print :CFBundleName' "$INFO_SRC")"
REPO=test/mach9
PREFIX="https://github.com/$REPO/releases/download"
OLD_FLOOR=26.4
NEW_FLOOR=27.0
VERSIONS=(0.0.1 0.0.2)
VERSION="$(workspace_version)"
[[ "$(compare_bundle_versions "$(bundle_version "$VERSION")" 0.0.2)" == 1 ]] \
  || die "the workspace version $VERSION is not above 0.0.2, the newest release of the test appcast"

TMP_DIR="$(mktemp -d -t test-appcast)"
SPARKLE_CACHE="$HOME/Library/Caches/Sparkle_generate_appcast"
SPARKLE_CACHE_OURS=1
if [[ -e "$SPARKLE_CACHE" ]]; then SPARKLE_CACHE_OURS=0; fi
cleanup() {
  rm -rf "$TMP_DIR"
  if [[ $SPARKLE_CACHE_OURS -eq 1 ]]; then rm -rf "$SPARKLE_CACHE"; fi
}
trap cleanup EXIT

FAILED=0
pass() { echo "ok:   $*"; }
fail() { echo "FAIL: $*"; FAILED=1; }

echo "==> Building appcast-tool"
TOOL="$TMP_DIR/appcast-tool"
xcrun swiftc -O -o "$TOOL" "$LAUNCHER_DIR/scripts/appcast-tool.swift" \
  || die "could not build appcast-tool.swift"

echo "==> Making a throwaway EdDSA key"
KEY_FILE="$TMP_DIR/ed25519.key"
(umask 077; head -c 32 /dev/urandom | base64 > "$KEY_FILE")
PUBLIC_KEY="$("$TOOL" public-key < "$KEY_FILE")"
echo "    public key $PUBLIC_KEY"

# The Info.plist appcast.sh checks the key and the minimum macOS version
# against: launcher/app/Info.plist with the test key and the minimum $1, or
# with none when $1 is empty.
INFO_PLIST="$TMP_DIR/Info.plist"
write_info_plist() {
  cp "$INFO_SRC" "$INFO_PLIST"
  $PLIST -c "Set :SUPublicEDKey $PUBLIC_KEY" "$INFO_PLIST"
  if [[ -n "$1" ]]; then
    $PLIST -c "Set :LSMinimumSystemVersion $1" "$INFO_PLIST"
  else
    $PLIST -c "Delete :LSMinimumSystemVersion" "$INFO_PLIST"
  fi
}

# Every run of appcast.sh takes the earlier appcast at $PRIOR and the DMGs
# in $ARCHIVES, and makes MAXIMUM_DELTAS deltas. Runs appcast.sh with the
# arguments given, its output in the log named $1, and sets STATUS to its
# exit status.
PRIOR="$TMP_DIR/prior.xml"
ARCHIVES="$TMP_DIR/archives"
LOGS="$TMP_DIR/logs"
MAXIMUM_DELTAS=20
mkdir -p "$ARCHIVES" "$LOGS"
run_appcast() {
  local log="$LOGS/$1.log"
  shift
  STATUS=0
  SPARKLE_ED_KEY="$(cat "$KEY_FILE")" \
    APPCAST_URL="$PRIOR" \
    APPCAST_ARCHIVES="$ARCHIVES" \
    APPCAST_INFO_PLIST="$INFO_PLIST" \
    APPCAST_REPO="$REPO" \
    APPCAST_MAXIMUM_DELTAS="$MAXIMUM_DELTAS" \
    APPCAST_MAXIMUM_VERSIONS="$((MAXIMUM_DELTAS + 1))" \
    "$APPCAST_SH" "$@" > "$log" 2>&1 || STATUS=$?
}

# --- the apps ---------------------------------------------------------------------

# Every app carries the same incompressible payload, so a delta is much
# smaller than a DMG and generate_appcast keeps it.
PAYLOAD="$TMP_DIR/payload"
head -c 524288 /dev/urandom > "$PAYLOAD"

# Pack <app>.app of the version $1 with the minimum macOS version $2 into
# the DMG $3, signed ad hoc.
make_dmg() {
  local short="$1" minimum="$2" dmg="$3" stage
  stage="$(mktemp -d "$TMP_DIR/stage.XXXXXX")"
  local app="$stage/$APP_NAME.app"
  local info="$app/Contents/Info.plist"
  mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
  cp /usr/bin/true "$app/Contents/MacOS/$APP_NAME"
  cp "$PAYLOAD" "$app/Contents/Resources/payload"
  printf '%s\n' "$short" > "$app/Contents/Resources/version"
  $PLIST -c "Add :CFBundleExecutable string $APP_NAME" "$info" >/dev/null
  $PLIST -c "Add :CFBundleIdentifier string $($PLIST -c 'Print :CFBundleIdentifier' "$INFO_SRC")" "$info"
  $PLIST -c "Add :CFBundleName string $APP_NAME" "$info"
  $PLIST -c "Add :CFBundlePackageType string APPL" "$info"
  $PLIST -c "Add :CFBundleShortVersionString string $short" "$info"
  $PLIST -c "Add :CFBundleVersion string $(bundle_version "$short")" "$info"
  $PLIST -c "Add :LSMinimumSystemVersion string $minimum" "$info"
  $PLIST -c "Add :SUPublicEDKey string $PUBLIC_KEY" "$info"
  codesign --force --sign - "$app" 2>/dev/null
  hdiutil create -srcfolder "$stage" -volname "$APP_NAME $short" \
    -fs APFS -format ULFO -quiet "$dmg"
  echo "    $short for macOS $minimum: $(basename "$dmg")"
}

echo "==> Packing the apps"
for short in "${VERSIONS[@]}"; do
  make_dmg "$short" "$OLD_FLOOR" "$ARCHIVES/$APP_NAME-$short.dmg"
done

# --- the appcast of the latest release --------------------------------------------

echo "==> Making the appcast of ${VERSIONS[1]}"
SEED="$TMP_DIR/seed"
mkdir -p "$SEED"
for short in "${VERSIONS[@]}"; do
  cp "$ARCHIVES/$APP_NAME-$short.dmg" "$SEED/"
  printf 'The notes of %s.\n' "$short" > "$SEED/$APP_NAME-$short.md"
done
# Its delta is LZFSE-compressed, appcast.sh's are not, so a delta into
# 0.0.2 made again in a later run is not the published one, as after a
# Sparkle update; only the published item has the published delta.
"$SPARKLE_BIN/generate_appcast" --ed-key-file - --embed-release-notes \
  --delta-compression lzfse \
  --maximum-deltas 20 --maximum-versions 21 "$SEED" < "$KEY_FILE" > "$LOGS/seed.log" 2>&1 \
  || { cat "$LOGS/seed.log" >&2; die "generate_appcast failed on the earlier releases"; }
"$TOOL" rewrite "$SEED/appcast.xml" "$PREFIX" "$APP_NAME"
cp "$SEED/appcast.xml" "$PRIOR"

# The lines of the item of the version $2 in the appcast $1.
item_of() {
  awk -v want="<sparkle:shortVersionString>$2</sparkle:shortVersionString>" '
    /<item>/ { block = ""; inside = 1; found = 0 }
    inside { block = block $0 "\n" }
    inside && index($0, want) { found = 1 }
    /<\/item>/ { if (found) { printf "%s", block; exit } inside = 0 }
  ' "$1"
}

grep -q "sparkle:deltaFrom=\"0.0.1\"" <<<"$(item_of "$PRIOR" 0.0.2)" \
  || die "the earlier appcast has no delta from 0.0.1 into 0.0.2"

# --- preflight ----------------------------------------------------------------------

echo "==> Preflight"
expect_preflight() {
  local minimum="$1" want="$2" name="preflight-${1:-none}"
  write_info_plist "$minimum"
  run_appcast "$name" --preflight "$VERSION"
  if [[ "$want" == pass && $STATUS -eq 0 ]]; then
    pass "--preflight accepts LSMinimumSystemVersion ${minimum:-(none)} after $OLD_FLOOR"
  elif [[ "$want" == refuse && $STATUS -ne 0 ]] && grep -q LSMinimumSystemVersion "$LOGS/$name.log"; then
    pass "--preflight refuses LSMinimumSystemVersion ${minimum:-(none)} after $OLD_FLOOR: $(grep '^error:' "$LOGS/$name.log" | head -1)"
  else
    fail "--preflight with LSMinimumSystemVersion ${minimum:-(none)} exited $STATUS, expected to $want; log:"
    sed 's/^/    /' "$LOGS/$name.log"
  fi
}
expect_preflight "$NEW_FLOOR" pass
expect_preflight "$OLD_FLOOR" pass
expect_preflight 26.0 pass
expect_preflight "" refuse
expect_preflight 27.x refuse

# --- the release --------------------------------------------------------------------

# Run appcast.sh, named $1 in the logs, on a release of the workspace
# version whose DMG has the minimum macOS version $2 and whose Info.plist
# has $3. Sets OUT to its release directory.
run_release() {
  local name="$1"
  OUT="$TMP_DIR/release-$name"
  echo "==> appcast.sh $VERSION, LSMinimumSystemVersion $2 in the DMG, $3 in Info.plist, $MAXIMUM_DELTAS deltas ($name)"
  mkdir -p "$OUT"
  make_dmg "$VERSION" "$2" "$OUT/$APP_NAME.dmg"
  write_info_plist "$3"
  run_appcast "release-$name" "$VERSION" "$OUT"
  if [[ -n "$KEEP" ]]; then
    mkdir -p "$KEEP"
    cp "$PRIOR" "$KEEP/prior-appcast.xml"
    cp "$LOGS"/*.log "$KEEP/"
    if [[ -f "$OUT/appcast.xml" ]]; then cp "$OUT/appcast.xml" "$KEEP/appcast-$name.xml"; fi
  fi
}

# Run appcast.sh, named $1 in the logs, on a release with the minimum macOS
# version $2, and check what it made: the new item has deltas from the
# earlier releases $3 (separated by spaces) and from no other.
check_release() {
  local name="$1" minimum="$2" sources="$3" appcast want have short
  run_release "$name" "$minimum" "$minimum"
  appcast="$OUT/appcast.xml"
  if [[ $STATUS -ne 0 ]]; then
    fail "appcast.sh exited $STATUS; log:"
    sed 's/^/    /' "$LOGS/release-$name.log"
    return
  fi
  pass "appcast.sh exited 0"

  for short in "${VERSIONS[@]}"; do
    want="$(item_of "$PRIOR" "$short")"
    have="$(item_of "$appcast" "$short")"
    if [[ -n "$want" && "$have" == "$want" ]]; then
      pass "the item of $short is the earlier appcast's, byte for byte"
    else
      fail "the item of $short differs from the earlier appcast's:"
      diff <(printf '%s' "$want") <(printf '%s' "$have") | sed 's/^/    /' || true
    fi
  done

  have="$(item_of "$appcast" "$VERSION")"
  if grep -q "<sparkle:minimumSystemVersion>$minimum</sparkle:minimumSystemVersion>" <<<"$have"; then
    pass "$VERSION has the minimum $minimum"
  else
    fail "$VERSION has no minimum $minimum"
  fi
  want="$(tr ' ' '\n' <<<"$sources" | sort)"
  have="$(sed -n 's/.*sparkle:deltaFrom="\([^"]*\)".*/\1/p' <<<"$have" | sort)"
  if [[ "$have" == "$want" ]]; then
    pass "$VERSION has the deltas from $sources"
  else
    fail "$VERSION has the deltas from $(tr '\n' ' ' <<<"$have"), expected $sources"
  fi

  # The DMG, appcast.xml and the deltas of the new item, and no delta into
  # an earlier release.
  want="$( { echo "$APP_NAME.dmg"; echo appcast.xml;
    "$TOOL" enclosures "$appcast" | awk -F '\t' -v v="$VERSION" '$1 == v && $2 == "delta" { print $3 }'; } | sort)"
  have="$(find "$OUT" -mindepth 1 -maxdepth 1 | sed 's|.*/||' | sort)"
  if [[ "$have" == "$want" ]]; then
    pass "the release directory holds $(tr '\n' ' ' <<<"$have")"
  else
    fail "the release directory holds"$'\n'"$have"$'\n'"expected"$'\n'"$want"
  fi
}

check_release raised "$NEW_FLOOR" "0.0.1 0.0.2"
check_release unchanged "$OLD_FLOOR" "0.0.1 0.0.2"
check_release lowered 26.0 "0.0.1 0.0.2"

# With one delta, appcast.sh gets only the DMG of 0.0.2, so generate_appcast
# has no source for a delta into it and keeps its item as published; nothing
# is put back. This case checks the result, not the restore.
MAXIMUM_DELTAS=1
check_release raised-one-delta "$NEW_FLOOR" 0.0.2
MAXIMUM_DELTAS=20

# A DMG built for another minimum than the Info.plist says: the appcast
# would carry the DMG's.
run_release mismatch "$NEW_FLOOR" "$OLD_FLOOR"
if [[ $STATUS -ne 0 && ! -e "$OUT/appcast.xml" ]] \
    && grep -q "^error: the item of $VERSION has the minimum macOS version $NEW_FLOOR" "$LOGS/release-mismatch.log"; then
  pass "appcast.sh refuses: $(grep '^error:' "$LOGS/release-mismatch.log" | head -1)"
else
  fail "appcast.sh exited $STATUS on a DMG for $NEW_FLOOR with $OLD_FLOOR in Info.plist, expected a refusal; log:"
  sed 's/^/    /' "$LOGS/release-mismatch.log"
fi

if [[ $FAILED -ne 0 ]]; then
  echo "==> FAILED"
  exit 1
fi
echo "==> Passed"
