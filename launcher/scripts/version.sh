#!/usr/bin/env bash
#
# The app's version, whose one source is the release tag (lib.sh says how a
# release version looks and which one each build carries).
#
# Usage:
#   launcher/scripts/version.sh
#       Print the CFBundleShortVersionString of a local build: the version
#       of the newest tag vX.Y.Z or vX.Y.Z-rc.N that HEAD descends from
#       (git describe), with a dash and HEAD abbreviated to 11 digits unless
#       HEAD is the tagged commit. Fails when no such tag is reachable, as
#       in a clone without its tags.
#   launcher/scripts/version.sh --bundle <version>
#       Print the CFBundleVersion of a release version.
#   launcher/scripts/version.sh --test-build <commit> <latest>
#       Print the CFBundleShortVersionString of a CI build of <commit> that
#       is no release: <latest>, the version of the latest published
#       release, a dash and the commit abbreviated to 11 digits. The build
#       carries <latest>'s CFBundleVersion, so Sparkle offers it the next
#       release and not <latest>.
#   launcher/scripts/version.sh --stamp [--short <short>] <bundle> [<version>]
#       Write CFBundleShortVersionString and CFBundleVersion into the
#       Contents/Info.plist of <bundle>, an app or a plug-in. Without
#       <version>, both are a local build's, as above. With it,
#       CFBundleShortVersionString is <version>, or <short> when given,
#       which has to be <version>, a dash and a commit, as --test-build
#       prints it; CFBundleVersion is always <version>'s.
#
# The Makefile stamps every bundle it assembles, so launcher/app/Info.plist
# and launcher/docktile/Info.plist carry no version of their own.

set -euo pipefail

source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

# Set a string key, whether the plist has it or not.
plist_set() {
  $PLIST -c "Delete :$1" "$3" >/dev/null 2>&1 || true
  $PLIST -c "Add :$1 string $2" "$3"
}

# Exit unless $1 is the release version $2, a dash and an abbreviated commit.
check_short_version() {
  local commit="${1#"$2"-}"
  [[ "$1" == "$2-"* && "$commit" =~ ^[0-9a-f]{7,40}$ ]] \
    || die "'$1' is not the version $2 with a commit (X.Y.Z-<commit>)"
}

case "${1:-}" in
  "")
    [[ $# -le 1 ]] || usage
    described_short_version
    echo ;;
  --bundle)
    [[ $# -eq 2 ]] || usage
    check_version "$2"
    bundle_version "$2"
    echo ;;
  --test-build)
    [[ $# -eq 3 ]] || usage
    [[ "$2" =~ ^[0-9a-f]{11,40}$ ]] || die "'$2' is not a commit hash of 11 digits or more"
    check_version "$3"
    printf '%s-%s\n' "$3" "${2:0:11}" ;;
  --stamp)
    shift
    short=""
    if [[ "${1:-}" == --short ]]; then
      [[ -n "${2:-}" ]] || die "--short needs a version"
      short="$2"
      shift 2
    fi
    [[ $# -eq 1 || $# -eq 2 ]] || usage
    plist="${1%/}/Contents/Info.plist"
    [[ -f "$plist" ]] || die "no Contents/Info.plist in $1"
    if [[ $# -eq 2 ]]; then
      version="$2"
      check_version "$version"
      if [[ -n "$short" ]]; then
        check_short_version "$short" "$version"
      else
        short="$version"
      fi
    else
      [[ -z "$short" ]] || die "--short needs a <version>"
      version="$(described_version)"
      short="$(described_short_version)"
    fi
    plist_set CFBundleShortVersionString "$short" "$plist"
    plist_set CFBundleVersion "$(bundle_version "$version")" "$plist" ;;
  -h|--help) usage 0 ;;
  *) usage ;;
esac
