#!/usr/bin/env bash
#
# Test how codesign-bundle.sh notarize packs its disk image when hdiutil
# create fails, on a small stand-in app.
#
# Usage:
#   launcher/scripts/test-codesign-bundle.sh
#
# It checks that
#   - with its first create failing, notarize logs the error and what hdiutil
#     info lists, retries, submits the image of the second create and exits 0;
#   - with every create failing, it gives up after 6 attempts and exits
#     non-zero without submitting anything, and its log has the last error,
#     what hdiutil info listed after each failure, and "could not create".
#
# Nothing is signed, uploaded or read from a keychain. Stand-ins for hdiutil,
# codesign, spctl and xcrun come first in PATH: codesign only reports a
# Developer ID signature that the app does not have, and xcrun answers
# stapler and notarytool itself. The test stops before the first run when
# PATH would find another xcrun, and the API key it passes to notarize is no
# key, so a real notarytool could not log in either.
#
# The runs with a failing create pause between the attempts, for about 25 s
# in total.

set -euo pipefail

source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

while [[ $# -gt 0 ]]; do
  case "$1" in
    -h|--help) usage 0 ;;
    *) usage ;;
  esac
done

require_macos

CODESIGN_BUNDLE="$LAUNCHER_DIR/scripts/codesign-bundle.sh"
TEAM=TEAMID0000

TMP_DIR="$(mktemp -d -t test-codesign-bundle)"
trap 'rm -rf "$TMP_DIR"' EXIT

FAILED=0
pass() { echo "ok:   $*"; }
fail() { echo "FAIL: $*"; FAILED=1; }

# --- the stand-ins ----------------------------------------------------------------

# Each appends what it was asked to a file in $NOTARIZE_TEST_STATE, and exits
# 99 on a call the test does not expect.
STUBS="$TMP_DIR/bin"
mkdir -p "$STUBS"

# The first NOTARIZE_TEST_CREATE_FAILS creates fail, printing nothing with
# -quiet, as hdiutil does. A create that works writes a stub file at the
# image's path, its last argument.
cat > "$STUBS/hdiutil" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
case "${1:-}" in
  create)
    printf '%s\n' "${!#}" >> "$NOTARIZE_TEST_STATE/creates"
    call="$(wc -l < "$NOTARIZE_TEST_STATE/creates" | tr -d ' ')"
    if (( call <= NOTARIZE_TEST_CREATE_FAILS )); then
      for arg in "$@"; do
        if [[ "$arg" == -quiet ]]; then exec > /dev/null 2>&1; fi
      done
      echo "hdiutil: stand-in create failure $call" >&2
      exit 1
    fi
    echo "stand-in image" > "${!#}"
    ;;
  info) echo "framework       : stand-in" ;;
  *) echo "unexpected: hdiutil $*" >&2; exit 99 ;;
esac
EOF

# Every Mach-O and bundle verifies and reports the same Developer ID
# signature, and every entitlements dump is the Wine loader's.
cat > "$STUBS/codesign" <<EOF
#!/bin/sh
case "\$*" in
  --verify*) ;;
  *--entitlements*)
    echo '<plist version="1.0"><dict><key>com.apple.developer.cross-architecture-support</key><true/></dict></plist>'
    ;;
  "-d -vv "*)
    echo "flags=0x10000(runtime)"
    echo "Authority=Developer ID Application: Stand-in ($TEAM)"
    echo "Timestamp=1 Jan 2000"
    echo "TeamIdentifier=$TEAM"
    ;;
  *) echo "unexpected: codesign \$*" >&2; exit 99 ;;
esac
EOF

# The app has no ticket until stapler staple.
cat > "$STUBS/xcrun" <<'EOF'
#!/bin/sh
echo "$*" >> "$NOTARIZE_TEST_STATE/xcrun"
case "$1 $2" in
  "stapler validate") test -f "$NOTARIZE_TEST_STATE/stapled" ;;
  "stapler staple") : > "$NOTARIZE_TEST_STATE/stapled" ;;
  "notarytool submit")
    echo "  id: stand-in-submission"
    echo "  status: Accepted"
    ;;
  *) echo "unexpected: xcrun $*" >&2; exit 99 ;;
esac
EOF

cat > "$STUBS/spctl" <<'EOF'
#!/bin/sh
exit 0
EOF
chmod +x "$STUBS/hdiutil" "$STUBS/codesign" "$STUBS/xcrun" "$STUBS/spctl"

[[ "$(PATH="$STUBS:$PATH" command -v xcrun)" == "$STUBS/xcrun" ]] \
  || die "the stand-in xcrun is not first in PATH"

echo "==> Making the stand-in app"
APP="$TMP_DIR/app/NotarizeTest.app"
LOADER="$APP/Contents/wine.app"
mkdir -p "$APP/Contents/MacOS" "$LOADER/Contents/MacOS"
cp /usr/bin/true "$APP/Contents/MacOS/NotarizeTest"
cp /usr/bin/true "$LOADER/Contents/MacOS/wine"
$PLIST -c "Add :CFBundleExecutable string NotarizeTest" "$APP/Contents/Info.plist" > /dev/null
$PLIST -c "Add :CFBundleExecutable string wine" "$LOADER/Contents/Info.plist" > /dev/null
echo "stand-in profile" > "$LOADER/Contents/embedded.provisionprofile"
echo "stand-in key" > "$TMP_DIR/key.p8"

# Run notarize, named $1 in the logs, with its first $2 creates failing. Sets
# STATE to the stand-ins' state directory, LOG to the log, STATUS to the exit
# status and CREATES to the number of create calls.
run_notarize() {
  STATE="$TMP_DIR/state-$1"
  LOG="$TMP_DIR/$1.log"
  echo "==> codesign-bundle.sh notarize with $2 creates failing ($1)"
  mkdir -p "$STATE"
  STATUS=0
  PATH="$STUBS:$PATH" NOTARIZE_TEST_STATE="$STATE" NOTARIZE_TEST_CREATE_FAILS="$2" \
    NOTARY_KEY_PATH="$TMP_DIR/key.p8" NOTARY_KEY_ID=stand-in NOTARY_ISSUER=stand-in \
    "$CODESIGN_BUNDLE" notarize "$APP" > "$LOG" 2>&1 || STATUS=$?
  echo "    exited $STATUS"
  CREATES=0
  if [[ -f "$STATE/creates" ]]; then CREATES="$(wc -l < "$STATE/creates" | tr -d ' ')"; fi
}

show_log() {
  sed 's/^/    /' "$LOG"
}

# --- the first create fails -------------------------------------------------------

run_notarize retry 1
if [[ $STATUS -eq 0 && "$CREATES" == 2 ]]; then
  pass "notarize retried the create and exited 0"
else
  fail "notarize exited $STATUS after $CREATES creates; log:"
  show_log
fi
if grep -q 'create attempt 1 failed' "$LOG" \
    && grep -q '^ *hdiutil: stand-in create failure 1$' "$LOG" \
    && grep -q '^ *framework *:' "$LOG"; then
  pass "the log has the error and hdiutil info of the failed attempt"
else
  fail "the log lacks the error or hdiutil info of the failed attempt; log:"
  show_log
fi
DMG="$(tail -1 "$STATE/creates" 2>/dev/null || true)"
if [[ -n "$DMG" ]] && grep -q -F "notarytool submit $DMG " "$STATE/xcrun"; then
  pass "it submitted the image to the stand-in notarytool"
else
  fail "it did not submit the image; log:"
  show_log
fi

# --- every create fails -----------------------------------------------------------

run_notarize create-fails 6
if [[ $STATUS -ne 0 && "$CREATES" == 6 ]]; then
  pass "notarize exited $STATUS after 6 creates"
else
  fail "notarize exited $STATUS after $CREATES creates; log:"
  show_log
fi
INFOS="$(grep -c '^ *framework *:' "$LOG" || true)"
if [[ "$INFOS" == 6 ]] \
    && grep -q '^ *hdiutil: stand-in create failure 6$' "$LOG" \
    && grep -q '^error: could not create ' "$LOG"; then
  pass "the log has the last error, hdiutil info of each and \"could not create\""
else
  fail "the log lacks the last error, hdiutil info of each ($INFOS) or \"could not create\"; log:"
  show_log
fi
if grep -q '^notarytool' "$STATE/xcrun"; then
  fail "it called notarytool without an image"
else
  pass "it submitted nothing"
fi

if [[ $FAILED -ne 0 ]]; then
  echo "==> FAILED"
  exit 1
fi
echo "==> Passed"
