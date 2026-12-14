#!/bin/bash
set -eo pipefail

# tag-notes.sh [--local | --checkout <dir>] <tag>
#
# Prints the release notes of the release <tag>: the message of the
# annotated tag, as `git tag -a --cleanup=verbatim -F <notes> <tag>` stored
# it (docs/maintenance.md, cutting a release), without the signature of a
# signed tag. A lightweight tag, which has no message, and a message of
# blanks only are refused.
#
# By default the tag is read from GitHub with gh, from this repository
# (mach9_repo in sources.sh): the tag run's checkout is shallow and holds
# the tagged commit, not the tag object. Needs a token for gh in GH_TOKEN or
# from `gh auth login`. --local reads it from this checkout instead, to
# check a tag before it is pushed, and --checkout from the git checkout
# <dir>.
#
# Exits 1 when the tag is missing or refused, 2 on a usage error.

SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
# REPO_DIR.
# shellcheck source=../lib/profile.sh
. "$SCRIPT_DIR/lib/profile.sh"
# github_name and mach9_repo.
# shellcheck source=../lib/sources.sh
. "$SCRIPT_DIR/lib/sources.sh"

usage() {
    echo "Usage: $0 [--local | --checkout <dir>] <tag>" >&2
    exit 2
}

die() {
    echo "Error: $*" >&2
    exit 1
}

CHECKOUT=""
while [ $# -gt 0 ]; do
    case "$1" in
        --local) CHECKOUT=$REPO_DIR; shift ;;
        --checkout)
            [ $# -ge 2 ] && [ -n "$2" ] || usage
            CHECKOUT=$2
            shift 2
            ;;
        -*) usage ;;
        *) break ;;
    esac
done
[ $# -eq 1 ] && [ -n "$1" ] || usage
TAG=$1

if [ -n "$CHECKOUT" ]; then
    where=$CHECKOUT
    type=$(git -C "$CHECKOUT" cat-file -t "refs/tags/$TAG" 2>/dev/null) \
        || die "$CHECKOUT has no tag $TAG"
else
    repo=$(github_name "$(mach9_repo)")
    [[ "$repo" =~ ^[^/:]+/[^/]+$ ]] \
        || die "this repository, '$(mach9_repo)', is not on GitHub"
    where=$repo
    # git/ref names one ref exactly; git/refs would also match prefixes.
    ref=$(gh api "repos/$repo/git/ref/tags/$TAG" --jq '.object.type + " " + .object.sha') \
        || die "could not read the tag $TAG of $repo"
    type=${ref%% *}
    sha=${ref#* }
fi

RETAG="tag again with git tag -f -a --cleanup=verbatim -F notes.md $TAG <commit> and git push -f origin $TAG (docs/maintenance.md, release notes)"

case "$type" in
    tag) ;;
    commit) die "$TAG in $where is a lightweight tag, without the release notes; $RETAG" ;;
    *) die "$TAG in $where names a $type, not a commit" ;;
esac

# Captured whole, so an empty message is refused before anything is printed.
if [ -n "$CHECKOUT" ]; then
    # The tag object's header, then a blank line, then the message.
    notes=$(git -C "$CHECKOUT" cat-file tag "refs/tags/$TAG" | sed '1,/^$/d') \
        || die "could not read the tag object of $TAG"
else
    notes=$(gh api "repos/$repo/git/tags/$sha" --jq .message) \
        || die "could not read the tag object $sha of $TAG in $repo"
fi
# A signed tag's message ends in its signature, which no reader of the
# notes wants: PGP SIGNATURE, SSH SIGNATURE, or SIGNED MESSAGE for x509.
notes=$(printf '%s\n' "$notes" | sed -E '/^-----BEGIN ([A-Z ]*SIGNATURE|SIGNED MESSAGE)-----$/,$d')
[ -n "$(printf '%s' "$notes" | tr -d '[:space:]')" ] \
    || die "$TAG in $where has an empty message, and its message is the release notes; $RETAG"
printf '%s\n' "$notes"
