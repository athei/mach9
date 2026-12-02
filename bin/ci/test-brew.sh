#!/usr/bin/env bash
#
# Test brew.sh's manifest, install and check against a fake Homebrew prefix,
# offline, without touching the Homebrew of the machine it runs on.
#
# Usage:
#   bin/ci/test-brew.sh
#
# It copies brew.sh, profile.sh (with DEPS_PREFIX pointed at the fake
# prefix) and pins/ into a temporary directory. The prefix has a stand-in
# brew, which answers brew info from a formula table, pours a "bottle" by
# making the keg with one dylib of the table's minos, and builds "from
# source" by giving every dylib of the keg MACOS_FLOOR's minos. The runner
# image the prefix starts as has every formula at 1.0, with freetype, gnutls
# and p11-kit, which the bundle carries, and pkgconf and llvm, which it does
# not, above the floor. The test checks that
#   - manifest lists the closure of pins/brew-formulae;
#   - check fails on the image's kegs and names the three bundled ones only,
#     and fails when no dylib of the bundled formulae has a minos;
#   - install with an empty cache builds the three from source, and the
#     cache lists and holds them;
#   - install from that cache, for the same manifest and for an older one,
#     puts them in place of the image's kegs and builds nothing;
#   - a formula built from source that gets a new version whose bottle is
#     above the floor too is built again, and the cache drops its old keg;
#   - one whose new version's bottle meets the floor is not built, and the
#     cache no longer lists it as built from source;
#   - install fails, naming the dylibs, when a build from source stays
#     above the floor;
#   - install refuses a cache without the list of kegs built from source.
#
# Needs macOS with the Xcode command line tools (clang, otool, vtool) and
# jq. It prints the log of every case when one fails.

set -euo pipefail

if [[ $# -gt 0 ]]; then
  echo "Usage: $0"
  exit 1
fi
if [[ "$(uname -s)" != Darwin ]]; then
  echo "Error: $0 needs macOS (otool, vtool)"
  exit 1
fi

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
TMP_DIR="$(mktemp -d -t test-brew)"
trap 'rm -rf "$TMP_DIR"' EXIT

FLOOR="$(SCRIPT_DIR="$REPO_DIR/bin" bash -c '. "$SCRIPT_DIR/lib/profile.sh"; echo "$MACOS_FLOOR"')"
P="$TMP_DIR/prefix"
export FAKE_DATA="$TMP_DIR/data"
export FAKE_FLOOR="$FLOOR"
mkdir -p "$FAKE_DATA" "$TMP_DIR/repo/bin/ci" "$TMP_DIR/repo/bin/lib" "$TMP_DIR/fakebin"

FAILED=0
pass() { echo "ok:   $*"; }
fail() { echo "FAIL: $*"; FAILED=1; }
expect() {
  local what="$1"
  shift
  if "$@"; then pass "$what"; else fail "$what"; fi
}

# The scripts under test, with the prefix pointed at the fake one.
cp "$REPO_DIR/bin/ci/brew.sh" "$TMP_DIR/repo/bin/ci/"
sed "s|^DEPS_PREFIX=/opt/homebrew\$|DEPS_PREFIX=$P|" "$REPO_DIR/bin/lib/profile.sh" \
  > "$TMP_DIR/repo/bin/lib/profile.sh"
grep -qx "DEPS_PREFIX=$P" "$TMP_DIR/repo/bin/lib/profile.sh" \
  || { echo "Error: profile.sh has no line DEPS_PREFIX=/opt/homebrew to point elsewhere"; exit 1; }
cp -R "$REPO_DIR/pins" "$TMP_DIR/repo/pins"
BREW_SH="$TMP_DIR/repo/bin/ci/brew.sh"

# The dylib every keg's dylib is made from, with its minos set by vtool.
echo 'int f(void) { return 1; }' > "$FAKE_DATA/t.c"
xcrun clang -arch arm64 -mmacosx-version-min="$FLOOR" -dynamiclib \
  -o "$FAKE_DATA/base.dylib" "$FAKE_DATA/t.c"

# The tools check runs, from PATH.
for t in meson cmake ninja pkg-config ccache; do
  printf '#!/bin/sh\nexit 0\n' > "$TMP_DIR/fakebin/$t"
  chmod +x "$TMP_DIR/fakebin/$t"
done
export PATH="$TMP_DIR/fakebin:$PATH"

# The stand-in brew. Every call is logged to $FAKE_DATA/brew.log.
cat > "$TMP_DIR/fake-brew" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
prefix="$(cd "$(dirname "$0")/.." && pwd)"
echo "brew $*" >> "$FAKE_DATA/brew.log"
cmd="$1"
shift
names=()
for a in "$@"; do
  case "$a" in -*) ;; *) names+=("$a") ;; esac
done
link_name() {
  local t
  t=$(readlink "$prefix/$1" 2>/dev/null) || return 0
  basename "$t"
}
# pour <name>: the keg of the table's version, with one dylib at the
# table's minos, linked as brew install and brew upgrade link it.
pour() {
  local v m k
  v=$(jq -r --arg n "$1" '.formulae[] | select(.full_name == $n) | .versions.stable' "$FAKE_DATA/formulae.json")
  m=$(jq -r --arg n "$1" '.formulae[] | select(.full_name == $n) | .fake_minos' "$FAKE_DATA/formulae.json")
  k="$prefix/Cellar/$1/$v"
  rm -rf "$k"
  mkdir -p "$k"
  if [ -n "$m" ]; then
    mkdir -p "$k/lib"
    vtool -set-build-version macos "$m" "$m" -replace -output "$k/lib/lib$1.1.dylib" \
      "$FAKE_DATA/base.dylib" 2>/dev/null
  fi
  ln -sfn "../Cellar/$1/$v" "$prefix/opt/$1"
  ln -sfn "../../../Cellar/$1/$v" "$prefix/var/homebrew/linked/$1"
}
case "$cmd" in
  update|postinstall|outdated) ;;
  info)
    state='{}'
    for n in "${names[@]}"; do
      vers=$(ls "$prefix/Cellar/$n" 2>/dev/null | jq -R . | jq -s .)
      state=$(jq --arg n "$n" --argjson v "$vers" --arg o "$(link_name "opt/$n")" \
        --arg l "$(link_name "var/homebrew/linked/$n")" '.[$n] = {v: $v, o: $o, l: $l}' <<< "$state")
    done
    jq --argjson s "$state" '{formulae: [.formulae[] | select($s[.full_name]) |
      $s[.full_name] as $x | . + {installed: [$x.v[] | {version: .}],
        outdated: ($x.o != "" and $x.o != .versions.stable),
        linked_keg: (if $x.l == "" then null else $x.l end)}]}' "$FAKE_DATA/formulae.json"
    ;;
  install|upgrade)
    for n in "${names[@]}"; do pour "$n"; done
    ;;
  unlink)
    for n in "${names[@]}"; do rm -f "$prefix/var/homebrew/linked/$n"; done
    ;;
  link)
    for n in "${names[@]}"; do
      ln -sfn "../../$(readlink "$prefix/opt/$n")" "$prefix/var/homebrew/linked/$n"
    done
    ;;
  reinstall)
    for n in "${names[@]}"; do
      keg=$(cd "$prefix/opt/$n" && pwd -P)
      libs=$(cd "$keg" && find . -name '*.dylib' -type f)
      rm -rf "$keg"
      mkdir -p "$keg"
      for l in $libs; do
        mkdir -p "$keg/$(dirname "$l")"
        vtool -set-build-version macos "${FAKE_REBUILD_MINOS:-$FAKE_FLOOR}" "$FAKE_FLOOR" -replace \
          -output "$keg/$l" "$FAKE_DATA/base.dylib" 2>/dev/null
      done
      echo "built from source" > "$keg/BUILT"
    done
    ;;
  *) echo "fake brew: no command $cmd" >&2; exit 1 ;;
esac
EOF
chmod +x "$TMP_DIR/fake-brew"

# The formulae, as <name>:<dependencies>:<minos of its dylib, none when
# empty>. Above the floor means one minor version above it.
ABOVE="$(awk -F. '{ printf "%d.%d", $1, $2 + 1 }' <<< "$FLOOR")"
FORMULAE="freetype:brotli,libpng:$ABOVE brotli::$FLOOR libpng::$FLOOR
gnutls:ca-certificates,gmp,libidn2,libtasn1,libunistring,nettle,p11-kit,gettext:$ABOVE
ca-certificates:: gmp::$FLOOR libidn2:libunistring,gettext:$FLOOR libtasn1::$FLOOR
libunistring::$FLOOR nettle:gmp:$FLOOR p11-kit:ca-certificates,libtasn1:$ABOVE
gettext::$FLOOR sdl2-compat:sdl3:$FLOOR sdl3::$FLOOR bison:: pkgconf::$ABOVE
llvm::$ABOVE spirv-llvm-translator:llvm:$FLOOR spirv-tools::$FLOOR cmake:: ninja::
meson:: glslang:: ccache::"

for e in $FORMULAE; do
  n=${e%%:*}
  r=${e#*:}
  jq -n --arg n "$n" --arg d "${r%%:*}" --arg m "${e##*:}" '{full_name: $n,
    dependencies: ($d | split(",") | map(select(length > 0))),
    recommended_dependencies: [], versions: {stable: "1.0"}, revision: 0,
    bottle: {stable: {rebuild: 0, files: {arm64_golden_gate: {sha256: "00"}}}},
    post_install_defined: false, post_install_steps: [], fake_minos: $m}'
done | jq -s '{formulae: .}' > "$FAKE_DATA/formulae.json"

# set_formula <name> <version> <minos>: Homebrew now has <version> of
# <name>, whose bottle has <minos>.
set_formula() {
  jq --arg n "$1" --arg v "$2" --arg m "$3" '.formulae |= map(if .full_name == $n then
    .versions.stable = $v | .fake_minos = $m else . end)' "$FAKE_DATA/formulae.json" \
    > "$FAKE_DATA/formulae.json.new"
  mv "$FAKE_DATA/formulae.json.new" "$FAKE_DATA/formulae.json"
}

# reset_prefix: the prefix as the runner image has it: every formula at 1.0
# with the table's minos, linked, and no brew calls logged.
reset_prefix() {
  local e n m k
  rm -rf "$P"
  mkdir -p "$P/bin" "$P/opt" "$P/var/homebrew/linked" "$P/etc"
  cp "$TMP_DIR/fake-brew" "$P/bin/brew"
  for e in $FORMULAE; do
    n=${e%%:*}
    m=${e##*:}
    k="$P/Cellar/$n/1.0"
    mkdir -p "$k"
    if [[ -n "$m" ]]; then
      mkdir -p "$k/lib"
      vtool -set-build-version macos "$m" "$m" -replace -output "$k/lib/lib$n.1.dylib" \
        "$FAKE_DATA/base.dylib" 2>/dev/null
    fi
    ln -s "../Cellar/$n/1.0" "$P/opt/$n"
    ln -s "../../../Cellar/$n/1.0" "$P/var/homebrew/linked/$n"
  done
  mkdir -p "$P/Cellar/bison/1.0/bin" "$P/Cellar/llvm/1.0/bin"
  printf '#!/bin/sh\nexit 0\n' > "$P/Cellar/bison/1.0/bin/bison"
  printf '#!/bin/sh\nexit 0\n' > "$P/Cellar/llvm/1.0/bin/llvm-config"
  chmod +x "$P/Cellar/bison/1.0/bin/bison" "$P/Cellar/llvm/1.0/bin/llvm-config"
  : > "$FAKE_DATA/brew.log"
}

# run <log> <arg>...: run brew.sh with <arg>, its output in $TMP_DIR/<log>,
# and set STATUS to its exit status.
run() {
  local log="$TMP_DIR/$1"
  shift
  STATUS=0
  bash "$BREW_SH" "$@" > "$log" 2>&1 || STATUS=$?
}

minos_of() { otool -l "$1" | awk '$1 == "minos" { print $2 }'; }
sorted() { LC_ALL=C sort "$1" | tr '\n' ' '; }
logged() { grep -qxF "$1" "$FAKE_DATA/brew.log"; }
not_logged() { ! grep -q "$1" "$FAKE_DATA/brew.log"; }
in_tar() { tar -tf "$1/kegs.tar" | grep -qxF "$2"; }
in_log() { grep -qF "$2" "$TMP_DIR/$1"; }
not_in_log() { ! grep -q "$2" "$TMP_DIR/$1"; }
built_at_floor() { [ -f "$1/BUILT" ] && [ "$(minos_of "$1/$LIB")" = "$FLOOR" ]; }
LIB="lib/libgnutls.1.dylib"

echo "==> manifest"
reset_prefix
run manifest.log manifest "$TMP_DIR/manifest"
expect "manifest succeeds" [ "$STATUS" -eq 0 ]
expect "manifest lists the 24 formulae of the closure" [ "$(wc -l < "$TMP_DIR/manifest" | tr -d ' ')" = 24 ]

echo "==> check on the image's kegs"
run check.log check "$TMP_DIR/manifest"
expect "check fails" [ "$STATUS" -eq 1 ]
expect "check names gnutls's dylib" in_log check.log "gnutls/1.0/$LIB: minos $ABOVE"
expect "check names freetype's dylib" in_log check.log "freetype/1.0/lib/libfreetype.1.dylib"
expect "check names p11-kit's dylib" in_log check.log "p11-kit/1.0/lib/libp11-kit.1.dylib"
expect "check leaves out pkgconf and llvm, which the bundle does not carry" \
  not_in_log check.log 'pkgconf/\|llvm/'

echo "==> check with no dylib in the bundled formulae"
reset_prefix
find "$P/Cellar" -name '*.dylib' -delete
run check-empty.log check "$TMP_DIR/manifest"
expect "check fails" [ "$STATUS" -eq 1 ]
expect "check says nothing was checked" grep -q "so nothing was checked" "$TMP_DIR/check-empty.log"

echo "==> install with an empty cache"
reset_prefix
CACHE="$TMP_DIR/cache"
run install.log install "$CACHE" "$TMP_DIR/manifest"
expect "install succeeds" [ "$STATUS" -eq 0 ]
expect "install builds the three from source" logged "brew reinstall --formula --build-from-source freetype gnutls p11-kit"
expect "the cache lists them as built from source" [ "$(sorted "$CACHE/rebuilt")" = "freetype/1.0 gnutls/1.0 p11-kit/1.0 " ]
expect "the cache holds gnutls's keg" in_tar "$CACHE" "Cellar/gnutls/1.0/$LIB"
expect "the cache holds gnutls's opt link" in_tar "$CACHE" opt/gnutls
expect "the cache lists gnutls as linked" grep -qx gnutls "$CACHE/linked"
expect "gnutls is at the floor" [ "$(minos_of "$P/Cellar/gnutls/1.0/$LIB")" = "$FLOOR" ]
expect "check passes" grep -q "dylibs of the bundled formulae meet the floor" "$TMP_DIR/install.log"
cp -R "$CACHE" "$TMP_DIR/cache-first"

echo "==> install from that cache, same manifest"
reset_prefix
run same.log install "$CACHE" "$TMP_DIR/manifest"
expect "install succeeds" [ "$STATUS" -eq 0 ]
expect "install builds nothing" not_logged reinstall
expect "the cached keg replaces the image's" grep -qF "gnutls/1.0 (built from source; replaces the runner's)" "$TMP_DIR/same.log"
expect "the cache is up to date" grep -q "is up to date" "$TMP_DIR/same.log"
expect "gnutls is the cached build at the floor" built_at_floor "$P/Cellar/gnutls/1.0"
expect "gnutls is linked again" [ "$(readlink "$P/var/homebrew/linked/gnutls")" = ../../../Cellar/gnutls/1.0 ]

echo "==> install from that cache, older manifest"
reset_prefix
sed 's/^sdl3 1.0 rebuild=0/sdl3 1.0 rebuild=1/' "$TMP_DIR/manifest" > "$TMP_DIR/manifest-sdl3"
run older.log install "$CACHE" "$TMP_DIR/manifest-sdl3"
expect "install succeeds" [ "$STATUS" -eq 0 ]
expect "install builds nothing" not_logged reinstall
expect "the cache is written for the new manifest" cmp -s "$CACHE/manifest" "$TMP_DIR/manifest-sdl3"
expect "the cache keeps the three" [ "$(sorted "$CACHE/rebuilt")" = "freetype/1.0 gnutls/1.0 p11-kit/1.0 " ]
expect "the cache holds them and nothing else" [ "$(sorted "$CACHE/kegs")" = "freetype/1.0 gnutls/1.0 p11-kit/1.0 " ]
expect "the cache holds p11-kit's build" in_tar "$CACHE" Cellar/p11-kit/1.0/BUILT

echo "==> a new version of gnutls whose bottle is above the floor"
reset_prefix
set_formula gnutls 1.1 "$ABOVE"
run manifest-1.1.log manifest "$TMP_DIR/manifest-1.1"
run new-above.log install "$CACHE" "$TMP_DIR/manifest-1.1"
expect "install succeeds" [ "$STATUS" -eq 0 ]
expect "install upgrades gnutls" logged "brew upgrade --formula gnutls"
expect "install builds gnutls alone from source" logged "brew reinstall --formula --build-from-source gnutls"
expect "the cache leaves out the old build" grep -qF "gnutls/1.0 (left out: the manifest has 1.1)" "$TMP_DIR/new-above.log"
expect "the cache lists the new build and drops the old one" [ "$(sorted "$CACHE/rebuilt")" = "freetype/1.0 gnutls/1.1 p11-kit/1.0 " ]
expect "the cache holds the new build only" [ "$(sorted "$CACHE/kegs")" = "freetype/1.0 gnutls/1.1 p11-kit/1.0 " ]
expect "gnutls 1.1 is at the floor" [ "$(minos_of "$P/Cellar/gnutls/1.1/$LIB")" = "$FLOOR" ]

echo "==> a new version of gnutls whose bottle meets the floor"
reset_prefix
set_formula gnutls 1.2 "$FLOOR"
run manifest-1.2.log manifest "$TMP_DIR/manifest-1.2"
run new-ok.log install "$CACHE" "$TMP_DIR/manifest-1.2"
expect "install succeeds" [ "$STATUS" -eq 0 ]
expect "install upgrades gnutls" logged "brew upgrade --formula gnutls"
expect "install builds nothing" not_logged reinstall
expect "the cache no longer lists gnutls as built from source" [ "$(sorted "$CACHE/rebuilt")" = "freetype/1.0 p11-kit/1.0 " ]
expect "the cache holds the poured gnutls 1.2" [ "$(sorted "$CACHE/kegs")" = "freetype/1.0 gnutls/1.2 p11-kit/1.0 " ]
set_formula gnutls 1.0 "$ABOVE"

echo "==> a build from source that stays above the floor"
reset_prefix
export FAKE_REBUILD_MINOS="$ABOVE"
run stays-above.log install "$TMP_DIR/cache-above" "$TMP_DIR/manifest"
unset FAKE_REBUILD_MINOS
expect "install fails" [ "$STATUS" -eq 1 ]
expect "install says the libraries are above the floor" \
  grep -qF "Error: these libraries of the bundled formulae need a newer macOS than the floor $FLOOR" "$TMP_DIR/stays-above.log"
expect "install names gnutls's dylib" grep -qF "gnutls/1.0/$LIB: minos $ABOVE" "$TMP_DIR/stays-above.log"

echo "==> a cache without the list of builds from source"
reset_prefix
mkdir -p "$TMP_DIR/cache-old"
for f in kegs.tar kegs opt linked files manifest; do
  cp "$TMP_DIR/cache-first/$f" "$TMP_DIR/cache-old/"
done
run old-cache.log install "$TMP_DIR/cache-old" "$TMP_DIR/manifest"
expect "install fails" [ "$STATUS" -eq 1 ]
expect "install says why" grep -q "has no rebuilt" "$TMP_DIR/old-cache.log"

if [[ $FAILED -ne 0 ]]; then
  for log in "$TMP_DIR"/*.log; do
    echo "==> $(basename "$log")"
    sed 's/^/    /' "$log"
  done
  echo "FAILED"
  exit 1
fi
echo "All checks passed."
