# Shared by the scripts in this directory. Sourced, never run:
#
#   source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
#
# release.yml sources it too, for is_candidate.
#
# Sets REPO_ROOT, LAUNCHER_DIR, BUILD_DIR, SPARKLE_DIR, SPARKLE_BIN, PLIST,
# INFO_REL, INFO_SRC and CREATE_ATTEMPTS and defines usage, die,
# require_macos, retry, create_image and the version helpers. Written for the
# bash 3.2 that ships with macOS, like the scripts that source it.

LAUNCHER_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REPO_ROOT="$(cd "$LAUNCHER_DIR/.." && pwd)"
PLIST=/usr/libexec/PlistBuddy

# The app's Info.plist, which carries the identifier, the feed URL and the
# public key.
INFO_REL=launcher/app/Info.plist
INFO_SRC="$REPO_ROOT/$INFO_REL"

# Where the Makefile and these scripts put what they build and download,
# under the repository's ignored target/. SPARKLE_DIR in the environment
# overrides where the pinned Sparkle release goes (fetch-sparkle.sh), and is
# the same directory the launcher's build.rs links against.
BUILD_DIR="$REPO_ROOT/target/launcher"
SPARKLE_DIR="${SPARKLE_DIR:-$BUILD_DIR/sparkle}"
SPARKLE_BIN="$SPARKLE_DIR/bin"

# The script that sourced this file, whose header usage prints.
LIB_CALLER="${BASH_SOURCE[1]}"

# Print the comment block at the top of the calling script (everything after
# the shebang up to the first line that is not a comment) and exit. With no
# argument it is the answer to a usage mistake: printed to stderr, exit 64.
# `usage 0` is the answer to --help: printed to stdout, exit 0.
usage() {
  local status="${1:-64}"
  local header
  header="$(awk 'NR > 1 && !/^#/ { exit } NR > 1 { sub(/^# ?/, ""); print }' "$LIB_CALLER")"
  if [[ "$status" -eq 0 ]]; then
    printf '%s\n' "$header"
  else
    printf '%s\n' "$header" >&2
  fi
  exit "$status"
}

die() {
  echo "error: $*" >&2
  exit 1
}

# Exit unless running on macOS. The optional argument names what the script
# needs from it, for the message.
require_macos() {
  [[ "$(uname)" == "Darwin" ]] || die "this script requires macOS${1:+ ($1)}"
}

# --- disk images ----------------------------------------------------------------

# Run the command after the first two arguments until it succeeds, up to $1
# attempts, with a growing pause between them, 1 s doubling up to 8 s. The
# attempts are counted rather than timed, since how long one takes on a hosted
# runner differs: up to 20 s for the create of make-dmg.sh, about 90 s for
# that of codesign-bundle.sh notarize. The output of each failed attempt goes
# to the log as "$2 attempt <n> failed". Returns 1 when no attempt succeeded.
# The caller sets RETRY_OUT to a file that takes the output of each attempt.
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

# hdiutil create -srcfolder attaches a temporary volume, copies the folder
# onto it and detaches it, and that detach can fail with "Resource busy"
# while another process still has the new volume open. Run create_image,
# which takes hdiutil create's arguments, under retry with CREATE_ATTEMPTS
# attempts, 23 s of pauses between them, and with -ov, which replaces what a
# failed attempt left, but not -quiet, which would hide why it failed. On a
# hosted runner six failed attempts of notarize can take about 10 minutes,
# those of make-dmg.sh about 2. After a failed attempt, the log also gets
# what hdiutil info lists, to show which images were attached then.
CREATE_ATTEMPTS=6
create_image() {
  local status=0
  hdiutil create "$@" || status=$?
  if (( status != 0 )); then
    echo "hdiutil info after the failed create:"
    hdiutil info || true
  fi
  return "$status"
}

# --- versions -------------------------------------------------------------------
#
# A release version is X.Y.Z, or X.Y.Z-rc.N for a release candidate of X.Y.Z,
# and is the tag vX.Y.Z or vX.Y.Z-rc.N without the v. The tag is its one
# source; no file in the repository names it. A release run takes it from
# its tag. Every other build carries the version of a release that exists
# already, so Sparkle offers it each later one: a CI build the latest
# published release's, a local build the newest tag its commit descends
# from (described_version).
#
# The bundle carries the release version as CFBundleShortVersionString and
# bundle_version's form of it as CFBundleVersion, which is what Sparkle
# compares. A build other than a release adds a dash and its commit to the
# CFBundleShortVersionString only.

# Whether $1 is a release version.
is_version() {
  [[ "$1" =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-rc\.[1-9][0-9]*)?$ ]]
}

# Whether the release version $1 is a release candidate's. A candidate is a
# GitHub prerelease with no appcast and no deltas, so no copy of the app is
# offered it. Everything that treats a candidate differently asks here.
is_candidate() {
  is_version "$1" && [[ "$1" == *-rc.* ]]
}

# Exit unless $1 is a release version.
check_version() {
  is_version "$1" || die "'$1' is not a release version (X.Y.Z or X.Y.Z-rc.N)"
}

# The CFBundleVersion of a release version: X.Y.Z as it is, X.Y.Z-rc.N as
# X.Y.ZrcN. Sparkle's comparator (SUStandardVersionComparator) stops reading
# a version at its first dash, so X.Y.Z-rc.N would compare equal to X.Y.Z.
# In X.Y.ZrcN, "rc" is a string part after the numbers, and a version with
# such a part sorts below the same numbers without it, so
# X.Y.Z-rc.N < X.Y.Z and earlier releases sort below both.
bundle_version() {
  if is_candidate "$1"; then
    printf '%src%s' "${1%-rc.*}" "${1##*-rc.}"
  else
    printf '%s' "$1"
  fi
}

# Compare two CFBundleVersions the way Sparkle does and print 1, 0 or -1 for
# $1 above, equal to or below $2. Only the forms bundle_version produces, and
# any count of numbers, are accepted (N(.N)* with an optional rcN), for which
# this matches SUStandardVersionComparator: missing numbers count as 0, and
# the same numbers with rcN sort below them without it.
compare_bundle_versions() {
  local a="$1" b="$2" a_rc="" b_rc="" i x y n
  local -a an bn
  [[ "$a" =~ ^[0-9]+(\.[0-9]+)*(rc[0-9]+)?$ ]] || die "cannot compare the version '$a'"
  [[ "$b" =~ ^[0-9]+(\.[0-9]+)*(rc[0-9]+)?$ ]] || die "cannot compare the version '$b'"
  if [[ "$a" == *rc* ]]; then a_rc="${a##*rc}"; a="${a%rc*}"; fi
  if [[ "$b" == *rc* ]]; then b_rc="${b##*rc}"; b="${b%rc*}"; fi
  IFS=. read -r -a an <<<"$a"
  IFS=. read -r -a bn <<<"$b"
  n="${#an[@]}"
  if (( ${#bn[@]} > n )); then n="${#bn[@]}"; fi
  for ((i = 0; i < n; i++)); do
    x="$((10#${an[i]:-0}))"
    y="$((10#${bn[i]:-0}))"
    if (( x > y )); then echo 1; return; fi
    if (( x < y )); then echo -1; return; fi
  done
  if [[ -z "$a_rc" && -z "$b_rc" ]]; then echo 0
  elif [[ -z "$a_rc" ]]; then echo 1
  elif [[ -z "$b_rc" ]]; then echo -1
  elif (( 10#$a_rc > 10#$b_rc )); then echo 1
  elif (( 10#$a_rc < 10#$b_rc )); then echo -1
  else echo 0
  fi
}

# The newest tag vX.Y.Z or vX.Y.Z-rc.N that HEAD descends from, as git
# describe finds it: "<release version> <commits since the tag> <HEAD>".
# Only first parents are followed, so a tag on a side branch merged later
# is never taken for a release of this line. A release candidate's tag
# counts: a build after it carries X.Y.Z-rc.N, above every earlier release
# and below X.Y.Z, so Sparkle offers it X.Y.Z next. When X.Y.Z tags the
# candidate's own commit, git describe takes the annotated tag made last,
# which is X.Y.Z's.
describe_head() {
  local described rest tag
  described="$(git -C "$REPO_ROOT" describe --tags --long --abbrev=40 --first-parent --match 'v[0-9]*' 2>/dev/null)" \
    || die "no tag vX.Y.Z is reachable from HEAD in $REPO_ROOT; fetch the tags: git -C $REPO_ROOT fetch --tags origin"
  # <tag>-<count>-g<commit>, and a release candidate's tag has dashes too.
  rest="${described%-g*}"
  tag="${rest%-*}"
  is_version "${tag#v}" \
    || die "$tag, the newest tag HEAD descends from, is neither vX.Y.Z nor vX.Y.Z-rc.N"
  printf '%s %s %s' "${tag#v}" "${rest##*-}" "${described##*-g}"
}

# The release version of a local build: that of the newest release tag its
# commit descends from (describe_head).
described_version() {
  local head
  head="$(describe_head)" || exit 1
  printf '%s' "${head%% *}"
}

# The CFBundleShortVersionString of a local build: described_version on the
# tagged commit, otherwise with a dash and the commit abbreviated to 11
# digits, as a CI build has it (version.sh --test-build).
described_short_version() {
  local head version count commit
  head="$(describe_head)" || exit 1
  read -r version count commit <<<"$head"
  if [[ "$count" == 0 ]]; then
    printf '%s' "$version"
  else
    printf '%s-%s' "$version" "${commit:0:11}"
  fi
}
