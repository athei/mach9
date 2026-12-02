#!/usr/bin/env bash
#
# Build the appcast of a release, with the deltas into it, on top of the
# appcast of the latest published release.
#
# Usage:
#   launcher/scripts/appcast.sh --preflight <version>
#   launcher/scripts/appcast.sh <version> <dir>
#
# <version> is the release version, X.Y.Z or X.Y.Z-rc.N (lib.sh). Both forms
# need SPARKLE_ED_KEY in the environment: Sparkle's private EdDSA key, as
# `generate_keys -x` exports it. It only ever reaches the Sparkle tools on
# their stdin and is never written to a file or printed.
#
# --preflight is the quick check before anything is built. It refuses when
#   - the version is not a release version;
#   - the workspace version in Cargo.toml is not X.Y.Z;
#   - release-notes/X.Y.Z.md is missing or empty;
#   - the public half of SPARKLE_ED_KEY is not SUPublicEDKey in
#     launcher/app/Info.plist, which every copy in the field checks updates
#     against;
#   - the current appcast lists this version or a higher one;
#   - LSMinimumSystemVersion is missing from launcher/app/Info.plist, or
#     is not a dotted version.
# It prints how LSMinimumSystemVersion compares with the minimum macOS
# version of the newest release listed. A raised or lowered minimum passes
# (step 4).
#
# Without it, <dir> holds the signed, notarized DMG of this release,
# <app>.dmg, and nothing else. Every release has its DMG under that name,
# which the download link asks releases/latest/download for. generate_appcast
# takes an archive's file name for its URL and for the name of its notes
# file, so it needs a distinct name for each: in the work directory, and only
# there, the DMG of release <short version> is <app>-<short version>.dmg.
# The script then
#   1. runs every check of --preflight;
#   2. fetches the current appcast and downloads the DMGs of the newest 20
#      releases it lists, the sources of the deltas, each from its release,
#      v<short version>, with `gh release download`, as
#      <app>-<short version>.dmg. The asset is the file the item's URL
#      names: <app>-<short version>.dmg in appcasts built before releases
#      had a single DMG, <app>.dmg in later ones.
#      generate_appcast keeps the item of a release it has no DMG for as it
#      is, and with 21 releases kept the one left is dropped anyway;
#   3. writes the release notes of each listed release, its <description>,
#      to <app>-<short version>.md, next to its DMG, so they survive
#      (generate_appcast drops the notes of a release it has no file for),
#      and links the new DMG in as <app>-<version>.dmg, with
#      release-notes/X.Y.Z.md next to it;
#   4. runs generate_appcast, which signs every archive, keeps 21 releases
#      and makes deltas from up to 20 earlier releases into the newest
#      release of each minimum macOS version. When this release changes
#      LSMinimumSystemVersion, that includes the newest release of the old
#      minimum, which is published already. The script deletes the deltas
#      into it, and every earlier release keeps its item as the current
#      appcast has it, deltas included, so a Mac below a raised minimum
#      keeps that release as its newest update. It then checks that the new
#      item has the minimum of Info.plist and that the newest release of
#      each other minimum is listed as published;
#   5. points every DMG at .../releases/download/v<short version>/<app>.dmg
#      and every delta at .../releases/download/v<short version>/<file>, on
#      GitHub; deltas belong to the release they update to. The EdDSA
#      signatures cover the files, not the URLs, so this changes no
#      signature. Releases up to 0.2.0 carry the same DMG under both names,
#      so their items keep their signatures too;
#   6. checks that every enclosure has a signature, which has to verify
#      with the key where the file is here, and a URL of that form, and
#      warns when the new release has fewer deltas than there are earlier
#      releases to make them from (those copies update with the whole DMG);
#   7. leaves appcast.xml and the new release's deltas in <dir>, next to its
#      DMG: the files to attach to the release.
# The earlier DMGs go into a work directory next to <dir>, which is deleted
# at the end, as is the cache generate_appcast unpacks every DMG into
# (~/Library/Caches/Sparkle_generate_appcast) when it did not exist before.
# `df -h` of the work directory is printed before and after.
#
# Environment, for tests:
#   APPCAST_URL       The current appcast, a URL or a file. Default: the one
#                     of the latest release of APPCAST_REPO.
#   APPCAST_ARCHIVES  A directory to take the earlier DMGs from instead of
#                     downloading them, each as <app>-<short version>.dmg.
#   APPCAST_REPO      The GitHub repository. Default: athei/mach9
#   APPCAST_INFO_PLIST
#                     The Info.plist with the SUPublicEDKey to check the key
#                     against and the LSMinimumSystemVersion to compare.
#                     Default: launcher/app/Info.plist
#   APPCAST_MAXIMUM_DELTAS, APPCAST_MAXIMUM_VERSIONS
#                     The 20 and 21 above, to test with fewer releases.
# test-appcast.sh runs this script through them.
#
# Needs the Xcode command line tools (swiftc), gh with a token for
# downloads, and the Sparkle tools from fetch-sparkle.sh.

set -euo pipefail

source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

APPCAST_REPO="${APPCAST_REPO:-athei/mach9}"
APPCAST_URL="${APPCAST_URL:-https://github.com/$APPCAST_REPO/releases/latest/download/appcast.xml}"
APPCAST_INFO_PLIST="${APPCAST_INFO_PLIST:-$INFO_SRC}"
DOWNLOAD_PREFIX="https://github.com/$APPCAST_REPO/releases/download"
MAXIMUM_DELTAS="${APPCAST_MAXIMUM_DELTAS:-20}"
MAXIMUM_VERSIONS="${APPCAST_MAXIMUM_VERSIONS:-21}"
# A release that has left the appcast is no delta source any more, so the
# appcast has to keep more releases than there are deltas.
if ! [[ "$MAXIMUM_DELTAS" =~ ^[0-9]+$ && "$MAXIMUM_VERSIONS" =~ ^[0-9]+$ ]] \
    || (( MAXIMUM_VERSIONS <= MAXIMUM_DELTAS )); then
  die "the appcast has to keep more releases ($MAXIMUM_VERSIONS) than there are deltas ($MAXIMUM_DELTAS)"
fi

PREFLIGHT=0
case "${1:-}" in
  --preflight) PREFLIGHT=1; shift; [[ $# -eq 1 ]] || usage ;;
  -h|--help) usage 0 ;;
  -*) die "unknown option: $1" ;;
  *) [[ $# -eq 2 ]] || usage ;;
esac
VERSION="$1"
OUT="${2:-}"

require_macos
check_version "$VERSION"
BASE="$(base_version "$VERSION")"
BUILD="$(bundle_version "$VERSION")"
[[ -f "$APPCAST_INFO_PLIST" ]] || die "no Info.plist at $APPCAST_INFO_PLIST"
APP_NAME="$($PLIST -c 'Print :CFBundleName' "$INFO_SRC")"
NOTES="$REPO_ROOT/release-notes/$BASE.md"

TMP_DIR="$(mktemp -d -t appcast)"
WORK=""
# Where generate_appcast unpacks every DMG it reads, about the size of the
# app per release, and keeps it after it exits. It is only a cache, but every
# generate_appcast run of this user shares it, so it is deleted only when
# this run created it: one that runs at the same time may be using it.
SPARKLE_CACHE="$HOME/Library/Caches/Sparkle_generate_appcast"
SPARKLE_CACHE_OURS=1
if [[ -e "$SPARKLE_CACHE" ]]; then SPARKLE_CACHE_OURS=0; fi
cleanup() {
  rm -rf "$TMP_DIR"
  if [[ -n "$WORK" ]]; then
    rm -rf "$WORK"
    if [[ $SPARKLE_CACHE_OURS -eq 1 ]]; then rm -rf "$SPARKLE_CACHE"; fi
  fi
}
trap cleanup EXIT

# --- checks that need nothing built --------------------------------------------

workspace="$(workspace_version)"
[[ "$workspace" == "$BASE" ]] \
  || die "Cargo.toml has the workspace version $workspace, this release is $VERSION; commit the version bump to $BASE first"
[[ -f "$NOTES" ]] || die "no release notes at ${NOTES#"$REPO_ROOT/"}"
[[ -n "$(tr -d '[:space:]' < "$NOTES")" ]] || die "the release notes at ${NOTES#"$REPO_ROOT/"} are empty"
[[ -n "${SPARKLE_ED_KEY:-}" ]] || die "SPARKLE_ED_KEY is not set"

echo "==> Building appcast-tool"
TOOL="$TMP_DIR/appcast-tool"
xcrun swiftc -O -o "$TOOL" "$LAUNCHER_DIR/scripts/appcast-tool.swift" \
  || die "could not build appcast-tool.swift"

# Every copy in the field verifies an update with the SUPublicEDKey it was
# shipped with, so a release signed with any other key is one nobody can
# install.
want_key="$($PLIST -c 'Print :SUPublicEDKey' "$APPCAST_INFO_PLIST" 2>/dev/null || true)"
[[ -n "$want_key" ]] || die "$APPCAST_INFO_PLIST has no SUPublicEDKey"
have_key="$(printf '%s\n' "$SPARKLE_ED_KEY" | "$TOOL" public-key)" \
  || die "SPARKLE_ED_KEY is not a key in generate_keys' format"
[[ "$have_key" == "$want_key" ]] \
  || die "the public half of SPARKLE_ED_KEY is $have_key, SUPublicEDKey is $want_key; this is not the key the app ships with"
echo "    SPARKLE_ED_KEY matches SUPublicEDKey $want_key"

# --- the current appcast ---------------------------------------------------------

# Fetch the appcast at APPCAST_URL into $1.
fetch_appcast() {
  echo "==> Fetching $APPCAST_URL"
  case "$APPCAST_URL" in
    https://*)
      curl -fsSL --proto '=https' --retry 3 -o "$1" "$APPCAST_URL" \
        || die "could not fetch $APPCAST_URL; a release needs the appcast of the latest one" ;;
    *) cp "$APPCAST_URL" "$1" ;;
  esac
}

# Exit unless this release is above every one in the appcast at $1. Sets
# LISTED to its items, one "version<TAB>short version<TAB>file<TAB>minimum
# macOS version" per line, and NEWEST to the line of the newest.
check_above() {
  local version short file minimum order
  LISTED="$("$TOOL" items "$1")"
  [[ -n "$LISTED" ]] || die "the appcast at $APPCAST_URL lists no release"
  NEWEST=""
  while IFS=$'\t' read -r version short file minimum; do
    echo "    listed: $short ($version), $file, macOS ${minimum:-any}"
    [[ "$short" != "$VERSION" ]] || die "the appcast already lists $VERSION"
    order="$(compare_bundle_versions "$BUILD" "$version")"
    [[ "$order" == 1 ]] \
      || die "this release's CFBundleVersion $BUILD is not above $version, which the appcast lists; Sparkle would never offer it"
    if [[ -z "$NEWEST" || "$(compare_bundle_versions "$version" "${NEWEST%%$'\t'*}")" == 1 ]]; then
      NEWEST="$version"$'\t'"$short"$'\t'"$file"$'\t'"$minimum"
    fi
  done <<<"$LISTED"
}

# Exit unless LSMinimumSystemVersion is a dotted version, and print how it
# compares with the minimum macOS version of the newest release listed
# (check_above). Sets MINIMUM to it. generate_appcast takes the new item's
# minimum from the app in the DMG, which has the Info.plist the Makefile
# copies from this one. Without it, Sparkle would offer the release to
# every macOS version. A raised or lowered minimum leaves an earlier release
# as the newest one of its minimum, which step 4 keeps as it is published.
check_minimum() {
  local short minimum
  MINIMUM="$($PLIST -c 'Print :LSMinimumSystemVersion' "$APPCAST_INFO_PLIST" 2>/dev/null || true)"
  [[ -n "$MINIMUM" ]] || die "$APPCAST_INFO_PLIST has no LSMinimumSystemVersion"
  [[ "$MINIMUM" =~ ^[0-9]+(\.[0-9]+)*$ ]] \
    || die "LSMinimumSystemVersion '$MINIMUM' in $APPCAST_INFO_PLIST is not a dotted version"
  IFS=$'\t' read -r _ short _ minimum <<<"$NEWEST"
  if [[ -z "$minimum" ]]; then
    echo "    LSMinimumSystemVersion $MINIMUM; $short, the newest listed, has no minimum macOS version"
    return
  fi
  case "$(compare_bundle_versions "$MINIMUM" "$minimum")" in
    1) echo "    LSMinimumSystemVersion $MINIMUM raises the $minimum of $short; $short stays the newest update below macOS $MINIMUM" ;;
    0) echo "    LSMinimumSystemVersion $MINIMUM, as in $short" ;;
    *) echo "    LSMinimumSystemVersion $MINIMUM lowers the $minimum of $short" ;;
  esac
}

if [[ $PREFLIGHT -eq 1 ]]; then
  fetch_appcast "$TMP_DIR/appcast.xml"
  check_above "$TMP_DIR/appcast.xml"
  check_minimum
  echo "==> Preflight passed for $VERSION (CFBundleVersion $BUILD)"
  exit 0
fi

# --- build -----------------------------------------------------------------------

for tool in generate_appcast sign_update; do
  [[ -x "$SPARKLE_BIN/$tool" ]] || die "no $tool in $SPARKLE_BIN; run fetch-sparkle.sh"
done
[[ -d "$OUT" ]] || die "not a directory: $OUT"
OUT="$(cd "$OUT" && pwd)"
DMG_NAME="$APP_NAME.dmg"
[[ -f "$OUT/$DMG_NAME" ]] || die "no $DMG_NAME in $OUT"
others="$(find "$OUT" -mindepth 1 -maxdepth 1 ! -name "$DMG_NAME" | head -5)"
[[ -z "$others" ]] || die "$OUT holds more than $DMG_NAME:"$'\n'"$others"

# The earlier releases' DMGs only feed generate_appcast, so they stay out of
# <dir>. Next to it, on the same volume, so the new DMG can be linked in.
WORK="$(mktemp -d "$(dirname "$OUT")/appcast-work.XXXXXX")"
echo "==> Disk space before"
df -h "$WORK"

fetch_appcast "$WORK/appcast.xml"
check_above "$WORK/appcast.xml"
check_minimum
# generate_appcast rewrites the one in the work directory.
PUBLISHED="$TMP_DIR/published.xml"
cp "$WORK/appcast.xml" "$PUBLISHED"

# The number of releases in LISTED above the CFBundleVersion $1.
newer_listed() {
  local other rest n=0
  while IFS=$'\t' read -r other rest; do
    if [[ "$(compare_bundle_versions "$other" "$1")" == 1 ]]; then n=$((n + 1)); fi
  done <<<"$LISTED"
  echo "$n"
}

# The short version of the newest release in LISTED of each minimum macOS
# version other than MINIMUM, one per line.
newest_of_other_minimums() {
  local minimum version short other newest newest_short
  while IFS= read -r minimum; do
    [[ "$minimum" != "$MINIMUM" ]] || continue
    newest=""
    while IFS=$'\t' read -r version short _ other; do
      [[ "$other" == "$minimum" ]] || continue
      if [[ -z "$newest" || "$(compare_bundle_versions "$version" "$newest")" == 1 ]]; then
        newest="$version"
        newest_short="$short"
      fi
    done <<<"$LISTED"
    echo "$newest_short"
  done <<<"$(cut -f4 <<<"$LISTED" | sort -u)"
}

# Only the delta sources: a DMG generate_appcast diffs. The item of an older
# release has no use for its DMG and stays as it is. Each is saved under the
# work directory's name for it, whatever the asset is called.
echo "==> Getting the DMGs of the newest $MAXIMUM_DELTAS listed releases"
while IFS=$'\t' read -r version short file _; do
  if (( $(newer_listed "$version") >= MAXIMUM_DELTAS )); then
    echo "    $file of $short not needed, its item stays as it is"
    continue
  fi
  archive="$APP_NAME-$short.dmg"
  if [[ -n "${APPCAST_ARCHIVES:-}" ]]; then
    cp "$APPCAST_ARCHIVES/$archive" "$WORK/$archive" || die "no $archive in $APPCAST_ARCHIVES"
  else
    gh release download "v$short" --repo "$APPCAST_REPO" --pattern "$file" --output "$WORK/$archive" \
      || die "could not download $file from the release v$short of $APPCAST_REPO"
  fi
  [[ -f "$WORK/$archive" ]] || die "release v$short has no asset $file"
  echo "    $file of $short as $archive"
done <<<"$LISTED"

echo "==> Release notes"
"$TOOL" notes "$WORK/appcast.xml" "$WORK" "$APP_NAME" | sed 's/^/    kept: /'
cp "$NOTES" "$WORK/$APP_NAME-$VERSION.md"
echo "    new:  ${NOTES#"$REPO_ROOT/"}"

ln "$OUT/$DMG_NAME" "$WORK/$APP_NAME-$VERSION.dmg" 2>/dev/null \
  || cp "$OUT/$DMG_NAME" "$WORK/$APP_NAME-$VERSION.dmg"

echo "==> Generating the appcast and deltas"
printf '%s\n' "$SPARKLE_ED_KEY" | "$SPARKLE_BIN/generate_appcast" \
  --ed-key-file - \
  --embed-release-notes \
  --maximum-deltas "$MAXIMUM_DELTAS" \
  --maximum-versions "$MAXIMUM_VERSIONS" \
  "$WORK"

# A signed appcast would carry a signature over the URLs rewritten below.
if grep -q 'sparkle-signatures' "$WORK/appcast.xml"; then
  die "generate_appcast signed the appcast itself, and rewriting its URLs would break that signature"
fi

# No delta of an earlier release is ever downloaded, so one here was made in
# this run, into the newest release of another minimum macOS version
# (step 4 above). That release is published as it is.
echo "==> Deleting the deltas into earlier releases"
while IFS=$'\t' read -r short kind file _; do
  if [[ "$kind" == delta && "$short" != "$VERSION" && -f "$WORK/$file" ]]; then
    rm "$WORK/$file"
    echo "    $file, into $short"
  fi
done < <("$TOOL" enclosures "$WORK/appcast.xml")

echo "==> Pointing the enclosures at $DOWNLOAD_PREFIX"
"$TOOL" rewrite "$WORK/appcast.xml" "$DOWNLOAD_PREFIX" "$APP_NAME"

# Every earlier release the new appcast lists keeps its item as the current
# appcast has it: those releases are published, with their assets. After
# the rewrite above, an item generate_appcast made again from the same DMG
# and deltas is the same already.
echo "==> Keeping the items of earlier releases"
restored="$("$TOOL" restore "$WORK/appcast.xml" "$PUBLISHED" "$VERSION")" \
  || die "could not put the items of the earlier releases back"
while IFS= read -r short; do
  if [[ -n "$short" ]]; then echo "    $short: put back as the current appcast has it"; fi
done <<<"$restored"

echo "==> Checking the items"
# Sparkle compares the new item's minimum, which generate_appcast took from
# the app in the DMG, so it has to be the one --preflight checked.
new_minimum="$("$TOOL" items "$WORK/appcast.xml" | awk -F '\t' -v v="$VERSION" '$2 == v { print $4 }')"
[[ "$new_minimum" == "$MINIMUM" ]] \
  || die "the item of $VERSION has the minimum macOS version ${new_minimum:-(none)} of the app in its DMG, LSMinimumSystemVersion in $APPCAST_INFO_PLIST is $MINIMUM"
echo "    $VERSION: macOS $new_minimum"
# The newest listed release of each other minimum macOS version stays the
# newest update of the Macs that this release's minimum leaves out.
while IFS= read -r short; do
  [[ -n "$short" ]] || continue
  "$TOOL" same "$WORK/appcast.xml" "$PUBLISHED" "$short" \
    || die "$short is the newest release for its minimum macOS version, and its item is not listed as the current appcast has it"
  echo "    $short: as published, the newest for its minimum macOS version"
done <<<"$(newest_of_other_minimums)"

echo "==> Checking the enclosures"
NEW_DELTAS=()
new_items=0
deltas=0
while IFS=$'\t' read -r short kind file signature url; do
  # Every DMG is <app>.dmg in its release and <app>-<short version>.dmg here.
  local_file="$file"
  if [[ "$kind" == full ]]; then
    [[ "$file" == "$DMG_NAME" ]] || die "the DMG of $short has the URL $url"
    local_file="$APP_NAME-$short.dmg"
  fi
  [[ "$url" == "$DOWNLOAD_PREFIX/v$short/$file" ]] || die "$local_file has the URL $url"
  [[ -n "$signature" ]] \
    || die "$local_file in the appcast has no EdDSA signature; does the app in it carry SUPublicEDKey $want_key?"
  # The deltas made into earlier releases are deleted above. One still here
  # would be attached to nothing, and the appcast would point at
  # v$short/$file, which does not exist.
  if [[ "$kind" == delta && "$short" != "$VERSION" && -f "$WORK/$file" ]]; then
    die "$file is a delta into the earlier release $short, which would never be published"
  fi
  if [[ -f "$WORK/$local_file" ]]; then
    printf '%s\n' "$SPARKLE_ED_KEY" \
      | "$SPARKLE_BIN/sign_update" --verify --ed-key-file - "$WORK/$local_file" "$signature" >/dev/null \
      || die "the signature of $local_file does not verify"
    verified="verified"
  else
    # A delta of an earlier release, or the DMG of a release older than the
    # delta sources: it stays in that release, and so does its signature.
    verified="not here, kept"
  fi
  echo "    $short $kind $file ($verified)"
  if [[ "$short" == "$VERSION" ]]; then
    if [[ "$kind" == full ]]; then
      new_items=$((new_items + 1))
    else
      NEW_DELTAS+=("$file")
      deltas=$((deltas + 1))
    fi
  fi
done < <("$TOOL" enclosures "$WORK/appcast.xml")
[[ $new_items -eq 1 ]] || die "the appcast has $new_items items for $VERSION"

listed="$(grep -c . <<<"$LISTED")"
expected=$(( listed < MAXIMUM_DELTAS ? listed : MAXIMUM_DELTAS ))
if (( deltas < expected )); then
  echo "warning: $deltas delta(s) for $listed earlier release(s); the others update with the whole DMG" >&2
fi

# The new DMG is in <dir> already.
for file in "${NEW_DELTAS[@]+"${NEW_DELTAS[@]}"}"; do
  mv "$WORK/$file" "$OUT/$file"
done
mv "$WORK/appcast.xml" "$OUT/appcast.xml"

echo "==> Disk space after"
df -h "$WORK"

echo "==> Done: $OUT"
ls -l "$OUT" | sed 's/^/    /'
