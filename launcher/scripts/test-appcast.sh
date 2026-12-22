#!/usr/bin/env bash
#
# Test appcast.sh on releases that raise, keep and lower
# LSMinimumSystemVersion, and make-release.sh on a release candidate and a
# release, offline, with a throwaway EdDSA key and small stand-in apps.
#
# Usage:
#   launcher/scripts/test-appcast.sh [--keep <dir>]
#
# It packs apps named after launcher/app/Info.plist into DMGs: 0.0.1 to
# 0.0.7 for macOS 26.4, more earlier releases than appcast.sh's cap on the
# delta sources, and the new release 0.1.0 for 27.0, 26.4 and 26.0. The
# appcast of the latest release lists 0.0.1 to 0.0.7, with the deltas from
# the others into 0.0.7; the test makes it with generate_appcast and
# appcast-tool the way appcast.sh does. Then it runs appcast.sh through
# APPCAST_URL, APPCAST_ARCHIVES and APPCAST_INFO_PLIST, with a
# generate_appcast that runs Sparkle's and records the DMGs in its work
# directory and the deltas it leaves there, and checks that
#   - --preflight accepts each of the three minimums, and refuses an
#     Info.plist without LSMinimumSystemVersion or with one that is not a
#     dotted version;
#   - for each of the three, and for the raised one with a single delta,
#     the run succeeds;
#   - generate_appcast gets the DMGs of the newest five earlier releases,
#     or of 0.0.7 alone with a single delta, and of the new one;
#   - it makes no delta but those of the new release, so none into 0.0.7
#     when the new release has another minimum;
#   - every item of the earlier appcast is in the new one byte for byte, so
#     a Mac below a raised minimum keeps 0.0.7, and its deltas, as its
#     newest update, and the releases older than the delta sources keep
#     their items;
#   - the new release's item has its minimum, the notes passed with
#     --notes and the deltas from the newest five earlier releases, or
#     from 0.0.7 alone with a single delta;
#   - its DMG, its deltas and appcast.xml are all that is in the release
#     directory, and the run warns of nothing;
#   - the run refuses a DMG built for another minimum than Info.plist's.
#
# Then it runs make-release.sh, which calls appcast.sh, in a repository of
# its own and with stand-ins for codesign-bundle.sh and make-dmg.sh, on the
# release candidate 0.1.0-rc.1 and, with that one published, on 0.1.0, and
# checks that
#   - the candidate passes --preflight and gets its DMG alone, no appcast
#     and no delta;
#   - 0.1.0 passes every check above, with the deltas from the newest five
#     earlier releases and none from the candidate, in an appcast that has
#     room for no more than the earlier releases and 0.1.0 and does not
#     list the candidate;
#   - appcast.sh refuses to build an appcast for a candidate, and
#     --preflight refuses a candidate that is not above the latest release
#     and any version while the current appcast lists a candidate.
#
# The key is 32 random bytes in base64, the format generate_keys exports,
# made for this run in a file in its temporary directory. appcast.sh gets
# it as SPARKLE_ED_KEY, as in CI, and every Sparkle tool reads it on stdin
# (--ed-key-file -), so none reads or writes the keychain. Nothing is
# downloaded, and gh is not used.
#
# generate_appcast caches every DMG it unpacks in
# ~/Library/Caches/Sparkle_generate_appcast; the test deletes that cache at
# the end when it did not exist before. When it did, the test first deletes
# the ignore markers a killed run of it can leave there.
#
# --keep <dir> copies the earlier and the new appcast, the log of every
# appcast.sh and make-release.sh run and the lists of what generate_appcast
# read and made into <dir>.
#
# Needs the Xcode command line tools (swiftc, clang, codesign, git), hdiutil
# and the Sparkle release from fetch-sparkle.sh.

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
VERSIONS=(0.0.1 0.0.2 0.0.3 0.0.4 0.0.5 0.0.6 0.0.7)
LATEST=0.0.7
# The releases appcast.sh makes deltas from by default: the newest five.
SOURCES="0.0.3 0.0.4 0.0.5 0.0.6 0.0.7"
# The release appcast.sh makes, above LATEST.
VERSION=0.1.0
# A release candidate of it.
CANDIDATE=0.1.0-rc.1

TMP_DIR="$(mktemp -d -t test-appcast)"
# generate_appcast's cache and whether this test created it, set once
# appcast-tool is built.
SPARKLE_CACHE=""
SPARKLE_CACHE_OURS=0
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

# The cache as generate_appcast finds it, which does not go by $HOME.
SPARKLE_CACHE="$("$TOOL" cache-dir)"
[[ -n "$SPARKLE_CACHE" ]] || die "could not find generate_appcast's cache"
if [[ ! -e "$SPARKLE_CACHE" ]]; then SPARKLE_CACHE_OURS=1; fi

# The ignore markers appcast.sh can write for the earlier releases of this
# test, one path per line.
test_markers() {
  local to from
  for to in "${VERSIONS[@]}"; do
    for from in "${VERSIONS[@]}"; do
      if [[ "$(compare_bundle_versions "$to" "$from")" == 1 ]]; then
        "$TOOL" ignore-marker "$APP_NAME" "$to" "$from"
      fi
    done
  done
}

# A run of this test that is killed can leave appcast.sh's markers in the
# cache, and one between two earlier releases would keep the seed's
# generate_appcast below from making that delta. Only those markers are
# deleted; nothing else in the cache is touched.
if [[ -d "$SPARKLE_CACHE" ]]; then
  while IFS= read -r marker; do
    rm -f "$marker"
  done <<<"$(test_markers)"
fi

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

# The Sparkle tools appcast.sh runs: sign_update as it is, and a
# generate_appcast that writes the names of the DMGs in the directory it is
# given to $APPCAST_TEST_RECORD.dmgs, runs Sparkle's, and writes the names
# of the deltas it left there to $APPCAST_TEST_RECORD.deltas. appcast.sh
# deletes its work directory, so this is where the test sees what
# generate_appcast read and made.
WRAPPED_SPARKLE="$TMP_DIR/sparkle"
mkdir -p "$WRAPPED_SPARKLE/bin"
ln -s "$SPARKLE_BIN/sign_update" "$WRAPPED_SPARKLE/bin/sign_update"
cat > "$WRAPPED_SPARKLE/bin/generate_appcast" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
dir="${!#}"
list() {
  find "$dir" -mindepth 1 -maxdepth 1 -name "*.$1" | sed 's|.*/||' | sort
}
list dmg > "$APPCAST_TEST_RECORD.dmgs"
"$APPCAST_TEST_SPARKLE_BIN/generate_appcast" "$@"
list delta > "$APPCAST_TEST_RECORD.deltas"
EOF
chmod +x "$WRAPPED_SPARKLE/bin/generate_appcast"

# Every run of appcast.sh takes the earlier appcast at $PRIOR, the DMGs in
# $ARCHIVES and the notes in $NOTES, as a tag run takes them from the
# release's tag, and makes MAXIMUM_DELTAS deltas, appcast.sh's default when
# it is empty. run_logged runs the command given after $1 that way, its
# output in the log named $1, $LOGS/$1.log, what generate_appcast read and
# made in $LOGS/$1.dmgs and $LOGS/$1.deltas, and sets STATUS to its exit
# status. run_appcast runs appcast.sh with the arguments given.
PRIOR="$TMP_DIR/prior.xml"
ARCHIVES="$TMP_DIR/archives"
LOGS="$TMP_DIR/logs"
NOTES="$TMP_DIR/notes.md"
MAXIMUM_DELTAS=""
mkdir -p "$ARCHIVES" "$LOGS"
printf '# %s %s\n\nThe notes of %s.\n' "$APP_NAME" "$VERSION" "$VERSION" > "$NOTES"
run_logged() {
  local record="$LOGS/$1"
  shift
  STATUS=0
  rm -f "$record.dmgs" "$record.deltas"
  SPARKLE_ED_KEY="$(cat "$KEY_FILE")" \
    SPARKLE_DIR="$WRAPPED_SPARKLE" \
    APPCAST_TEST_SPARKLE_BIN="$SPARKLE_BIN" \
    APPCAST_TEST_RECORD="$record" \
    APPCAST_URL="$PRIOR" \
    APPCAST_ARCHIVES="$ARCHIVES" \
    APPCAST_INFO_PLIST="$INFO_PLIST" \
    APPCAST_REPO="$REPO" \
    APPCAST_MAXIMUM_DELTAS="$MAXIMUM_DELTAS" \
    "$@" > "$record.log" 2>&1 || STATUS=$?
}
run_appcast() {
  local name="$1"
  shift
  run_logged "$name" "$APPCAST_SH" --notes "$NOTES" "$@"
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

echo "==> Making the appcast of $LATEST"
SEED="$TMP_DIR/seed"
mkdir -p "$SEED"
for short in "${VERSIONS[@]}"; do
  cp "$ARCHIVES/$APP_NAME-$short.dmg" "$SEED/"
  printf 'The notes of %s.\n' "$short" > "$SEED/$APP_NAME-$short.md"
done
# Its deltas are LZFSE-compressed, appcast.sh's are not, so a delta into
# $LATEST made again in a later run is not the published one, as after a
# Sparkle update; only the published item has the published deltas.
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

grep -q "sparkle:deltaFrom=\"0.0.1\"" <<<"$(item_of "$PRIOR" "$LATEST")" \
  || die "the earlier appcast has no delta from 0.0.1 into $LATEST"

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

# Copy the appcasts and logs so far into $KEEP, the appcast in $OUT as that
# of the case $1.
keep() {
  [[ -n "$KEEP" ]] || return 0
  mkdir -p "$KEEP"
  cp "$PRIOR" "$KEEP/prior-appcast.xml"
  cp "$LOGS"/* "$KEEP/"
  if [[ -f "$OUT/appcast.xml" ]]; then cp "$OUT/appcast.xml" "$KEEP/appcast-$1.xml"; fi
}

# Run appcast.sh, named $1 in the logs, on a release of $VERSION whose DMG
# has the minimum macOS version $2 and whose Info.plist has $3. Sets OUT to
# its release directory.
run_release() {
  local name="$1"
  OUT="$TMP_DIR/release-$name"
  echo "==> appcast.sh $VERSION, LSMinimumSystemVersion $2 in the DMG, $3 in Info.plist, ${MAXIMUM_DELTAS:-the default number of} deltas ($name)"
  mkdir -p "$OUT"
  make_dmg "$VERSION" "$2" "$OUT/$APP_NAME.dmg"
  write_info_plist "$3"
  run_appcast "release-$name" "$VERSION" "$OUT"
  keep "$name"
}

# Run appcast.sh, named $1 in the logs, on a release with the minimum macOS
# version $2 and check what it made, with deltas from the earlier releases
# $3 (check_made).
check_release() {
  run_release "$1" "$2" "$2"
  check_made "release-$1" "$2" "$3"
}

# Check what the run logged as $1 made in $OUT of the release $VERSION with
# the minimum macOS version $2: generate_appcast read the DMGs of the
# earlier releases $3 (separated by spaces) and of no other, the new item
# has deltas from them, and the appcast lists no more than the earlier
# releases and $VERSION.
check_made() {
  local minimum="$2" sources="$3" appcast="$OUT/appcast.xml" record="$LOGS/$1" want have short
  if [[ $STATUS -ne 0 ]]; then
    fail "the run exited $STATUS; log:"
    sed 's/^/    /' "$record.log"
    return
  fi
  pass "the run exited 0"
  if ! grep '^warning:' "$record.log"; then
    pass "the run warned of nothing"
  else
    fail "the run warned"
  fi

  want="$( { echo "$APP_NAME-$VERSION.dmg";
    for short in $sources; do echo "$APP_NAME-$short.dmg"; done; } | sort)"
  have="$(cat "$record.dmgs")"
  if [[ "$have" == "$want" ]]; then
    pass "generate_appcast read the DMGs of $sources and $VERSION"
  else
    fail "generate_appcast read the DMGs"$'\n'"$have"$'\n'"expected"$'\n'"$want"
  fi

  # A delta into an earlier release would be made only to be thrown away.
  want="$("$TOOL" enclosures "$appcast" | awk -F '\t' -v v="$VERSION" '$1 == v && $2 == "delta" { print $3 }' | sort)"
  have="$(cat "$record.deltas")"
  if [[ "$have" == "$want" ]]; then
    pass "generate_appcast made the deltas into $VERSION and no other"
  else
    fail "generate_appcast made the deltas"$'\n'"$have"$'\n'"expected those of $VERSION"$'\n'"$want"
  fi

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

  want="$(printf '%s\n' "${VERSIONS[@]}" "$VERSION" | sort)"
  have="$("$TOOL" items "$appcast" | cut -f2 | sort)"
  if [[ "$have" == "$want" ]]; then
    pass "the appcast lists the earlier releases and $VERSION alone"
  else
    fail "the appcast lists"$'\n'"$have"$'\n'"expected"$'\n'"$want"
  fi

  have="$(item_of "$appcast" "$VERSION")"
  if grep -q "<sparkle:minimumSystemVersion>$minimum</sparkle:minimumSystemVersion>" <<<"$have"; then
    pass "$VERSION has the minimum $minimum"
  else
    fail "$VERSION has no minimum $minimum"
  fi
  if grep -qF "The notes of $VERSION." <<<"$have"; then
    pass "$VERSION has the notes given to appcast.sh"
  else
    fail "$VERSION has not the notes given to appcast.sh"
  fi
  want="$(tr ' ' '\n' <<<"$sources" | sort)"
  have="$(sed -n 's/.*sparkle:deltaFrom="\([^"]*\)".*/\1/p' <<<"$have" | sort)"
  if [[ "$have" == "$want" ]]; then
    pass "$VERSION has the deltas from $sources"
  else
    fail "$VERSION has the deltas from $(tr '\n' ' ' <<<"$have"), expected $sources"
  fi

  # The DMG, appcast.xml and the deltas of the new item.
  want="$( { echo "$APP_NAME.dmg"; echo appcast.xml;
    "$TOOL" enclosures "$appcast" | awk -F '\t' -v v="$VERSION" '$1 == v && $2 == "delta" { print $3 }'; } | sort)"
  have="$(find "$OUT" -mindepth 1 -maxdepth 1 | sed 's|.*/||' | sort)"
  if [[ "$have" == "$want" ]]; then
    pass "the release directory holds $(tr '\n' ' ' <<<"$have")"
  else
    fail "the release directory holds"$'\n'"$have"$'\n'"expected"$'\n'"$want"
  fi
}

check_release raised "$NEW_FLOOR" "$SOURCES"
check_release unchanged "$OLD_FLOOR" "$SOURCES"
check_release lowered 26.0 "$SOURCES"

# With one delta, appcast.sh gets only the DMG of $LATEST, so generate_appcast
# has no source for a delta into it and keeps its item as published; nothing
# is put back. This case checks the result, not the restore.
MAXIMUM_DELTAS=1
check_release raised-one-delta "$NEW_FLOOR" "$LATEST"
MAXIMUM_DELTAS=""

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

# --- release candidates ---------------------------------------------------------------

# make-release.sh takes its checkout from where it lies, so it runs in a
# repository of its own, with the scripts under test, the Info.plist above
# and a commit, since it refuses uncommitted changes. codesign-bundle.sh and
# make-dmg.sh are stand-ins there: the first does nothing, the second hands
# over $MAKE_RELEASE_TEST_DMG.
echo "==> Making a repository for make-release.sh"
TREE="$TMP_DIR/repository"
write_info_plist "$OLD_FLOOR"
mkdir -p "$TREE/launcher/app" "$TREE/launcher/scripts"
cp "$INFO_PLIST" "$TREE/launcher/app/Info.plist"
for file in make-release.sh appcast.sh appcast-tool.swift lib.sh; do
  cp "$LAUNCHER_DIR/scripts/$file" "$TREE/launcher/scripts/"
done
cat > "$TREE/launcher/scripts/codesign-bundle.sh" <<'EOF'
#!/usr/bin/env bash
EOF
cat > "$TREE/launcher/scripts/make-dmg.sh" <<'EOF'
#!/usr/bin/env bash
[[ "$1" == --out ]] && cp "$MAKE_RELEASE_TEST_DMG" "$2"
EOF
chmod +x "$TREE/launcher/scripts/codesign-bundle.sh" "$TREE/launcher/scripts/make-dmg.sh"
# Without the user's git configuration, which can ask for signed commits.
test_git() {
  GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1 \
    git -C "$TREE" -c user.name=test -c user.email=test@example.invalid "$@"
}
test_git init -q
test_git add .
test_git commit -q -m test

# What make-release.sh checks in a bundle: an executable for the minimum
# macOS version that links Sparkle, in the app and in its Dock tile plug-in.
LINKED="$TMP_DIR/linked"
xcrun clang -x c -mmacosx-version-min="$OLD_FLOOR" -F "$SPARKLE_DIR" -framework Sparkle \
  -Wl,-rpath,@executable_path/../Frameworks -o "$LINKED" - <<<'int main(void) { return 0; }' \
  || die "could not build the stand-in launcher"

# Run make-release.sh, named $1 in the logs, on a bundle and a DMG of the
# version $2. Sets OUT to its release directory.
run_make_release() {
  local name="$1" version="$2" app="$TMP_DIR/bundle-$1/$APP_NAME.app" bundle exe
  OUT="$TMP_DIR/release-$name"
  echo "==> make-release.sh $version ($name)"
  for bundle in "$app" "$app/Contents/PlugIns/GameLauncherDockTile.docktileplugin"; do
    mkdir -p "$bundle/Contents/MacOS"
    cp "$INFO_PLIST" "$bundle/Contents/Info.plist"
    exe="$($PLIST -c 'Print :CFBundleExecutable' "$INFO_PLIST")"
    cp "$LINKED" "$bundle/Contents/MacOS/$exe"
  done
  mkdir -p "$app/Contents/Frameworks/Sparkle.framework"
  "$LAUNCHER_DIR/scripts/version.sh" --stamp "$app" "$version"
  make_dmg "$version" "$OLD_FLOOR" "$TMP_DIR/$name.dmg"
  MAKE_RELEASE_TEST_DMG="$TMP_DIR/$name.dmg" run_logged "$name" \
    "$TREE/launcher/scripts/make-release.sh" --version "$version" --notes "$NOTES" --out "$OUT" "$app"
  keep "$name"
}

# A candidate passes the preflight and gets its DMG alone, and nothing even
# starts generate_appcast.
run_make_release make-release-candidate "$CANDIDATE"
log="$LOGS/make-release-candidate.log"
have="$(find "$OUT" -mindepth 1 -maxdepth 1 2>/dev/null | sed 's|.*/||' | sort)"
if [[ $STATUS -eq 0 && "$have" == "$APP_NAME.dmg" && ! -e "$LOGS/make-release-candidate.dmgs" ]] \
    && grep -q "^==> Preflight passed for $CANDIDATE " "$log"; then
  pass "make-release.sh leaves $have alone for $CANDIDATE, without an appcast or a delta"
else
  fail "make-release.sh exited $STATUS for $CANDIDATE and left"$'\n'"$have"$'\n'"expected $APP_NAME.dmg alone; log:"
  sed 's/^/    /' "$log"
fi

# The release the candidate leads to, with the candidate published: its DMG
# can be had, and had it left an appcast, $VERSION would be built on that,
# so a candidate that is counted shows in the checks. The appcast has room
# for the earlier releases and $VERSION alone, all for the same macOS, so
# one more would push the oldest out.
cp "$TMP_DIR/make-release-candidate.dmg" "$ARCHIVES/$APP_NAME-$CANDIDATE.dmg"
if [[ -f "$OUT/appcast.xml" ]]; then cp "$OUT/appcast.xml" "$PRIOR"; fi
APPCAST_MAXIMUM_VERSIONS=$(( ${#VERSIONS[@]} + 1 )) run_make_release make-release-final "$VERSION"
check_made make-release-final "$OLD_FLOOR" "$SOURCES"

# Exit status and message of a run of appcast.sh, named $1 in the logs, that
# has to refuse with a message that matches $2.
expect_refusal() {
  if [[ $STATUS -ne 0 ]] && grep -q "^error: .*$2" "$LOGS/$1.log"; then
    pass "appcast.sh refuses: $(grep '^error:' "$LOGS/$1.log" | head -1)"
  else
    fail "appcast.sh exited $STATUS, expected a refusal with '$2'; log:"
    sed 's/^/    /' "$LOGS/$1.log"
  fi
}
echo "==> appcast.sh on release candidates"
OUT="$TMP_DIR/release-candidate"
mkdir -p "$OUT"
cp "$TMP_DIR/make-release-candidate.dmg" "$OUT/$APP_NAME.dmg"
run_appcast candidate "$CANDIDATE" "$OUT"
expect_refusal candidate "$CANDIDATE is a release candidate"
run_appcast candidate-below --preflight "$LATEST-rc.1"
expect_refusal candidate-below "is not above $LATEST"
keep candidate
# A current appcast that lists a candidate, the item of $LATEST renamed.
sed -e "s|<sparkle:shortVersionString>$LATEST<|<sparkle:shortVersionString>$CANDIDATE<|" \
  -e "s|<sparkle:version>$LATEST<|<sparkle:version>$(bundle_version "$CANDIDATE")<|" \
  "$PRIOR" > "$TMP_DIR/listed.xml"
mv "$TMP_DIR/listed.xml" "$PRIOR"
run_appcast candidate-listed --preflight "$VERSION"
expect_refusal candidate-listed "lists the release candidate $CANDIDATE"

# appcast.sh deletes a Sparkle cache it created, and otherwise the ignore
# markers it wrote into it.
if [[ -d "$SPARKLE_CACHE" ]]; then
  left=""
  while IFS= read -r marker; do
    if [[ -e "$marker" ]]; then left+="$marker"$'\n'; fi
  done <<<"$(test_markers)"
  if [[ -z "$left" ]]; then
    pass "no ignore marker of the test is left in $SPARKLE_CACHE"
  else
    fail "ignore markers left in $SPARKLE_CACHE:"$'\n'"$left"
  fi
fi

if [[ $FAILED -ne 0 ]]; then
  echo "==> FAILED"
  exit 1
fi
echo "==> Passed"
