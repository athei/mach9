#!/usr/bin/env bash
#
# Build the appcast of a release, with the deltas into it, on top of the
# appcast of the latest published release.
#
# Usage:
#   launcher/scripts/appcast.sh --preflight --notes <notes> <version>
#   launcher/scripts/appcast.sh --notes <notes> <version> <dir>
#
# <version> is the release version, X.Y.Z (lib.sh). --preflight takes a
# release candidate's too, X.Y.Z-rc.N, which make-release.sh checks like a
# release; the second form refuses it, since a candidate has no appcast and
# no deltas. <notes> is a file with the release notes, the Markdown the
# update window shows: the message of the release's tag
# (bin/ci/tag-notes.sh). Both forms need
# SPARKLE_ED_KEY in the environment: Sparkle's private EdDSA key, as
# `generate_keys -x` exports it. It only ever reaches the Sparkle tools on
# their stdin and is never written to a file or printed.
#
# --preflight is the quick check before anything is built. It refuses when
#   - the version is not a release version;
#   - <notes> is missing or empty;
#   - the public half of SPARKLE_ED_KEY is not SUPublicEDKey in
#     launcher/app/Info.plist, which every copy in the field checks updates
#     against;
#   - the current appcast lists this version or a higher one, or a release
#     candidate;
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
#   2. fetches the current appcast and downloads the DMGs of the newest
#      MAXIMUM_DELTAS releases it lists, the sources of the deltas, each
#      from its release, v<short version>, with `gh release download`, as
#      <app>-<short version>.dmg. The asset is the file the item's URL
#      names: <app>-<short version>.dmg in appcasts built before releases
#      had a single DMG, <app>.dmg in later ones.
#      generate_appcast keeps the item of a release it has no DMG for as it
#      is;
#   3. writes the release notes of each listed release, its <description>,
#      to <app>-<short version>.md, next to its DMG, so they survive
#      (generate_appcast drops the notes of a release it has no file for),
#      and links the new DMG in as <app>-<version>.dmg, with <notes> next
#      to it;
#   4. runs generate_appcast, which signs every archive, keeps
#      MAXIMUM_VERSIONS releases of each minimum macOS version and makes
#      deltas from up to MAXIMUM_DELTAS earlier releases into the newest
#      release of each minimum. After a change of LSMinimumSystemVersion,
#      that includes the newest release of the old minimum while it is a
#      delta source, which is published already. Before the run the script
#      writes generate_appcast's ignore marker for every delta between two
#      delta sources, so it makes only the deltas into this release, and
#      every earlier release keeps its item as the current appcast has it,
#      deltas included, so a Mac below a raised minimum keeps that release
#      as its newest update. It then checks that the new item has the
#      minimum of Info.plist and that the newest release of each other
#      minimum is listed as published;
#   5. points every DMG at .../releases/download/v<short version>/<app>.dmg
#      and every delta at .../releases/download/v<short version>/<file>, on
#      GitHub; deltas belong to the release they update to. The EdDSA
#      signatures cover the files, not the URLs, so this changes no
#      signature. Releases up to 0.2.0 carry the same DMG under both names,
#      so their items keep their signatures too;
#   6. checks that every enclosure has a signature, which has to verify
#      with the key where the file is here, and a URL of that form, and
#      warns when the new release has fewer deltas than there are delta
#      sources (a copy on a release without a delta updates with the whole
#      DMG);
#   7. leaves appcast.xml and the new release's deltas in <dir>, next to its
#      DMG: the files to attach to the release.
# The earlier DMGs go into a work directory next to <dir>, which is deleted
# at the end, as is the cache generate_appcast unpacks every DMG into
# (~/Library/Caches/Sparkle_generate_appcast) when it did not exist before;
# otherwise only the ignore markers the script wrote there are deleted.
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
#                     MAXIMUM_DELTAS and MAXIMUM_VERSIONS above, to test
#                     with other counts.
#   SPARKLE_DIR       Where the Sparkle tools are (lib.sh).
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
# Every delta source is a DMG to download, unpack and diff against the new
# app, which on a release that rebuilds Wine is the whole bundle. A copy on
# an older release updates with the whole DMG.
MAXIMUM_DELTAS="${APPCAST_MAXIMUM_DELTAS:-5}"
# generate_appcast keeps this many releases of each minimum macOS version,
# so the newest release of every minimum stays listed. A lower count would
# drop the items of published releases from the appcast and save nothing:
# the item of a release that is no delta source is kept as it is, without
# its DMG.
MAXIMUM_VERSIONS="${APPCAST_MAXIMUM_VERSIONS:-21}"
# A release that has left the appcast is no delta source any more, so the
# appcast has to keep more releases than there are deltas.
if ! [[ "$MAXIMUM_DELTAS" =~ ^[0-9]+$ && "$MAXIMUM_VERSIONS" =~ ^[0-9]+$ ]] \
    || (( MAXIMUM_VERSIONS <= MAXIMUM_DELTAS )); then
  die "the appcast has to keep more releases ($MAXIMUM_VERSIONS) than there are deltas ($MAXIMUM_DELTAS)"
fi

PREFLIGHT=0
NOTES=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --preflight) PREFLIGHT=1; shift ;;
    --notes) NOTES="${2:?--notes needs a file}"; shift 2 ;;
    -h|--help) usage 0 ;;
    -*) die "unknown option: $1" ;;
    *) break ;;
  esac
done
[[ $# -eq $((2 - PREFLIGHT)) ]] || usage
[[ -n "$NOTES" ]] || die "--notes is required: the release notes, the message of the release's tag (bin/ci/tag-notes.sh)"
VERSION="$1"
OUT="${2:-}"

require_macos
check_version "$VERSION"
if [[ $PREFLIGHT -eq 0 ]] && is_candidate "$VERSION"; then
  die "$VERSION is a release candidate, which has no appcast: no copy is to be offered it"
fi
BUILD="$(bundle_version "$VERSION")"
[[ -f "$APPCAST_INFO_PLIST" ]] || die "no Info.plist at $APPCAST_INFO_PLIST"
APP_NAME="$($PLIST -c 'Print :CFBundleName' "$INFO_SRC")"

TMP_DIR="$(mktemp -d -t appcast)"
WORK=""
# generate_appcast's cache and whether this run created it, set once
# appcast-tool is built.
SPARKLE_CACHE=""
SPARKLE_CACHE_OURS=0
# The ignore markers this run wrote into that cache (step 4).
MARKERS=()
cleanup() {
  local marker
  rm -rf "$TMP_DIR"
  for marker in "${MARKERS[@]+"${MARKERS[@]}"}"; do rm -f "$marker"; done
  if [[ -n "$WORK" ]]; then
    rm -rf "$WORK"
    if [[ $SPARKLE_CACHE_OURS -eq 1 ]]; then rm -rf "$SPARKLE_CACHE"; fi
  fi
}
trap cleanup EXIT

# --- checks that need nothing built --------------------------------------------

[[ -f "$NOTES" ]] || die "no release notes at $NOTES"
[[ -n "$(tr -d '[:space:]' < "$NOTES")" ]] || die "the release notes at $NOTES are empty"
[[ -n "${SPARKLE_ED_KEY:-}" ]] || die "SPARKLE_ED_KEY is not set"

echo "==> Building appcast-tool"
TOOL="$TMP_DIR/appcast-tool"
xcrun swiftc -O -o "$TOOL" "$LAUNCHER_DIR/scripts/appcast-tool.swift" \
  || die "could not build appcast-tool.swift"

# Where generate_appcast unpacks every DMG it reads, about the size of the
# app per release, and keeps it after it exits, with its ignore markers.
# appcast-tool finds it the way generate_appcast does, which does not go by
# $HOME. It is only a cache, but every generate_appcast run of this user
# shares it, so it is deleted only when this run created it: one that runs
# at the same time may be using it. Nothing above creates it.
SPARKLE_CACHE="$("$TOOL" cache-dir)" || die "could not find generate_appcast's cache"
[[ -n "$SPARKLE_CACHE" ]] || die "could not find generate_appcast's cache"
if [[ ! -e "$SPARKLE_CACHE" ]]; then SPARKLE_CACHE_OURS=1; fi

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

# Exit unless this release is above every one in the appcast at $1 and none
# of them is a release candidate. Sets LISTED to its items, one
# "version<TAB>short version<TAB>file<TAB>minimum macOS version" per line,
# and NEWEST to the line of the newest. The delta sources and their number
# come from LISTED, and generate_appcast keeps what the appcast lists, so a
# candidate in it would be offered on, be a delta source and take the place
# of a release. None gets there: the appcast is the latest release's, never
# a prerelease's, and this script builds none for a candidate. One that is
# there all the same is refused, not dropped: the copies in the field see
# it already, so the published appcast has to be put right.
check_above() {
  local version short file minimum order
  LISTED="$("$TOOL" items "$1")"
  [[ -n "$LISTED" ]] || die "the appcast at $APPCAST_URL lists no release"
  NEWEST=""
  while IFS=$'\t' read -r version short file minimum; do
    echo "    listed: $short ($version), $file, macOS ${minimum:-any}"
    ! is_candidate "$short" \
      || die "the appcast at $APPCAST_URL lists the release candidate $short; take its item out of the latest release's appcast.xml first"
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
SOURCES=()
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
  SOURCES+=("$version")
  echo "    $file of $short as $archive"
done <<<"$LISTED"

# generate_appcast makes deltas into the newest release of each minimum
# macOS version it has the DMG of. After a change of LSMinimumSystemVersion,
# at this release or an earlier one, that includes the newest release of
# the old minimum while it is a delta source. That release is published
# with its deltas and keeps its item as the current appcast has it (below),
# so those deltas would be diffed only to be thrown away, on every release
# until it is no delta source. generate_appcast skips a delta while its
# ignore marker exists, a file in its cache that it writes itself for a
# delta too large to keep; it neither makes nor lists nor signs that delta.
# A marker for every delta between two delta sources leaves only the deltas
# into this release.
echo "==> Marking the deltas between earlier releases as not to be made"
for to in "${SOURCES[@]+"${SOURCES[@]}"}"; do
  for from in "${SOURCES[@]+"${SOURCES[@]}"}"; do
    [[ "$(compare_bundle_versions "$to" "$from")" == 1 ]] || continue
    marker="$("$TOOL" ignore-marker "$APP_NAME" "$to" "$from")" \
      || die "could not get the ignore marker of the delta from $from into $to"
    if [[ ! -e "$marker" ]]; then
      mkdir -p "$(dirname "$marker")"
      : > "$marker"
      MARKERS+=("$marker")
    fi
    echo "    $from into $to"
  done
done

echo "==> Release notes"
"$TOOL" notes "$WORK/appcast.xml" "$WORK" "$APP_NAME" | sed 's/^/    kept: /'
cp "$NOTES" "$WORK/$APP_NAME-$VERSION.md"
echo "    new:  $NOTES"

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
# this run although its ignore marker was written: the name generate_appcast
# looks for is not the one written, for example when the app in the DMG is
# not <app>.app. That release is published as it is, so the delta is only
# deleted, and the run took longer than it had to.
echo "==> Checking that no delta into an earlier release was made"
while IFS=$'\t' read -r short kind file _; do
  if [[ "$kind" == delta && "$short" != "$VERSION" && -f "$WORK/$file" ]]; then
    rm "$WORK/$file"
    echo "warning: generate_appcast made $file, a delta into the earlier release $short, despite its ignore marker; deleted" >&2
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
  # A delta made into an earlier release is deleted above. One still here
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
  echo "warning: $deltas delta(s) from the newest $expected earlier release(s), the delta sources; a copy on one without a delta updates with the whole DMG" >&2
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
