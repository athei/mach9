#!/usr/bin/env bash
#
# Test how make-dmg.sh creates and detaches its read-write image when hdiutil
# create or detach fails, on a small stand-in app.
#
# Usage:
#   launcher/scripts/test-make-dmg.sh [--keep <dir>]
#
# It runs make-dmg.sh with a stand-in hdiutil first in PATH, which runs
# /usr/bin/hdiutil for everything but a failing create or detach, and checks
# that
#   - with its first two creates failing after 16 s each, each leaving a
#     file at the image's path, make-dmg.sh retries the create and its log
#     has each failure's error;
#   - with every detach failing for its first 10 s, make-dmg.sh retries,
#     detaches the volume without -force and leaves no image attached,
#     exits 0, and its DMG holds the app and the marker that keeps
#     Spotlight off the volume;
#   - with the first detach unmounting the volume but failing to eject the
#     disk, and the image's disk listed last in the attach output, the next
#     detach detaches the disk and it exits 0;
#   - with every detach failing, forced or not, it exits non-zero, and its
#     log has the error of the forced attempt, which is the last one, and
#     lsof's line for a file the stand-in holds open on the volume;
#   - with every create failing, it gives up after 6 attempts and exits
#     non-zero, and its log has the last error, what hdiutil info listed
#     after each failure, and "could not create";
#   - the image of each run is detached in the end.
#
# A stand-in osascript reads the Finder styling script and does nothing, so
# the test needs no Automation permission for Finder and opens no window,
# and the stand-in hdiutil attaches with -nobrowse, so Finder does not show
# the volume.
# The run whose detach always fails leaves its image attached, since its
# hdiutil refuses every detach; the test stops the process holding the file
# and detaches the image with /usr/bin/hdiutil, also when it fails or is
# interrupted, trying the forced detach up to 10 times.
#
# --keep <dir> copies the log of each make-dmg.sh run into <dir>.
#
# Needs the Xcode command line tools (swift) and hdiutil.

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

MAKE_DMG="$LAUNCHER_DIR/scripts/make-dmg.sh"
REAL_HDIUTIL=/usr/bin/hdiutil
APP_NAME=MakeDmgTest
SHORT=0.0.1

TMP_DIR="$(mktemp -d -t test-make-dmg)"

# The disk, /dev/diskN, of the image at the path $1 while hdiutil lists it as
# attached; otherwise nothing. It goes by the image's path, since a disk
# number can be reused. As in make-dmg.sh, the disk is the device without a
# slice whose hint, the second column, is not the APFS container type.
image_disk() {
  "$REAL_HDIUTIL" info 2>/dev/null | awk -F '\t' -v image="$1" '
    /^=+$/ { ours = 0 }
    /^image-path / { sub(/^image-path *: /, ""); ours = ($0 == image) }
    ours && !found && $1 ~ /^\/dev\/disk[0-9]+$/ \
        && $2 != "EF57347C-0000-11AA-AA11-00306543ECAC" {
      print $1
      found = 1
    }
  '
}

# The disk of the image that the run whose stand-in state is in $1 attached,
# as image_disk gives it.
run_disk() {
  if [[ -f "$1/image" ]]; then
    image_disk "$(cat "$1/image")"
  fi
}

RELEASE_ATTEMPTS=10

# Stop the file holder of the run whose stand-in state is in $1, and detach
# its image with -force while it is still attached, up to RELEASE_ATTEMPTS
# times, 1 s apart. A forced detach can fail with "Resource busy" and succeed
# when tried again, and under load one attempt can take 15 s, so the attempts
# are counted rather than timed. Prints hdiutil's error of each failed
# attempt; the output of the last attempt stays in $1/detach.out.
release_run() {
  local state="$1" pid waited=0 disk attempt=0
  if [[ -f "$state/holder" ]]; then
    pid="$(cat "$state/holder")"
    kill "$pid" 2>/dev/null || true
    # The first forced detach waits until the holder has exited, up to 5 s,
    # so it does not race the holder's exit. The holder is no child of this
    # shell, so wait cannot reap it.
    while kill -0 "$pid" 2>/dev/null && (( waited < 50 )); do
      sleep 0.1
      waited=$((waited + 1))
    done
    rm -f "$state/holder"
  fi
  disk="$(run_disk "$state")"
  while [[ -n "$disk" ]] && (( attempt < RELEASE_ATTEMPTS )); do
    attempt=$((attempt + 1))
    if ! "$REAL_HDIUTIL" detach "$disk" -force >"$state/detach.out" 2>&1; then
      echo "    forced detach $attempt of $disk failed:"
      sed 's/^/      /' "$state/detach.out"
    fi
    disk="$(run_disk "$state")"
    # hdiutil info can list the image for a moment after a detach.
    if [[ -n "$disk" ]]; then
      sleep 1
      disk="$(run_disk "$state")"
    fi
  done
}

cleanup() {
  local state disk
  for state in "$TMP_DIR"/state-*; do
    if [[ -d "$state" ]]; then
      release_run "$state"
      disk="$(run_disk "$state")"
      if [[ -n "$disk" ]]; then
        echo "error: could not detach $disk, the image $(cat "$state/image")" >&2
      fi
    fi
  done
  # The DMG the first run made, while it is attached for its check.
  disk="$(image_disk "$TMP_DIR/retry.dmg")"
  if [[ -n "$disk" ]]; then
    "$REAL_HDIUTIL" detach "$disk" -force >/dev/null 2>&1 || true
  fi
  rm -rf "$TMP_DIR"
}
trap cleanup EXIT

FAILED=0
pass() { echo "ok:   $*"; }
fail() { echo "FAIL: $*"; FAILED=1; }

# --- the stand-ins ----------------------------------------------------------------

# hdiutil: attach writes the image's path, its last argument, to
# $MAKE_DMG_TEST_STATE/image and runs the real one with -nobrowse added, so
# the volume stays out of Finder, which would show it and could hold it
# busy, keeping its output in $MAKE_DMG_TEST_STATE/attach.out. create
# appends its image path, its last argument, to
# $MAKE_DMG_TEST_STATE/creates, and while that file has no more than
# MAKE_DMG_TEST_CREATE_FAILS lines, it writes a stub file at that path, as a
# failed create can leave one, waits MAKE_DMG_TEST_CREATE_SLEEP seconds, as
# a create on a hosted runner can take 20 s, and fails with "stand-in create
# failure <n>", n counting the create calls, printing nothing with -quiet,
# as hdiutil does. detach appends the volume's mount point, from the attach
# output, to $MAKE_DMG_TEST_STATE/mounts and fails with "stand-in detach
# failure <n>", n counting the detach calls, while MAKE_DMG_TEST_FAIL is
# "always" or more seconds than have passed since the first detach call. On
# its first failure with "always" it starts a process that holds the
# volume's background picture open, for lsof to find, and writes its pid to
# $MAKE_DMG_TEST_STATE/holder. With "half", the first detach unmounts the
# volume and fails with "couldn't eject ... - Resource busy", leaving the
# disk attached, as a real detach did on a hosted runner, and attach moves
# the first entry of its output, usually the image's disk, to the end, since
# hdiutil lists the entries in no fixed order. Every other call runs the
# real hdiutil.
STUBS="$TMP_DIR/bin"
mkdir -p "$STUBS"
cat > "$STUBS/hdiutil" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
if [[ "${1:-}" == attach ]]; then
  printf '%s\n' "${!#}" > "$MAKE_DMG_TEST_STATE/image"
  if [[ "$MAKE_DMG_TEST_FAIL" == half ]]; then
    order=(perl -0pe 's{(<array>\s*)(<dict>.*?</dict>\s*)(.*?)(</array>)}{$1$3$2$4}s')
  else
    order=(cat)
  fi
  /usr/bin/hdiutil attach -nobrowse "${@:2}" | "${order[@]}" \
    | tee "$MAKE_DMG_TEST_STATE/attach.out"
  exit 0
fi
if [[ "${1:-}" == create ]]; then
  printf '%s\n' "${!#}" >> "$MAKE_DMG_TEST_STATE/creates"
  call="$(wc -l < "$MAKE_DMG_TEST_STATE/creates" | tr -d ' ')"
  if (( call <= MAKE_DMG_TEST_CREATE_FAILS )); then
    echo "stand-in partial image" > "${!#}"
    sleep "$MAKE_DMG_TEST_CREATE_SLEEP"
    # -quiet closes hdiutil's stdout and stderr.
    for arg in "$@"; do
      if [[ "$arg" == -quiet ]]; then exec > /dev/null 2>&1; fi
    done
    echo "hdiutil: stand-in create failure $call" >&2
    exit 1
  fi
fi
if [[ "${1:-}" == detach ]]; then
  state="$MAKE_DMG_TEST_STATE"
  now="$(date +%s)"
  if [[ ! -f "$state/first" ]]; then echo "$now" > "$state/first"; fi
  mount="$(grep -A1 '<key>mount-point</key>' "$state/attach.out" \
    | sed -n 's:.*<string>\(.*\)</string>.*:\1:p' | head -1)"
  printf '%s\n' "$mount" >> "$state/mounts"
  call="$(wc -l < "$state/mounts" | tr -d ' ')"
  if [[ "$MAKE_DMG_TEST_FAIL" == half ]]; then
    if (( call == 1 )); then
      /usr/sbin/diskutil unmount "$mount" > /dev/null
      echo "hdiutil: couldn't eject \"${2#/dev/}\" - Resource busy" >&2
      exit 16
    fi
  elif [[ "$MAKE_DMG_TEST_FAIL" == always ]] \
      || (( now - $(cat "$state/first") < MAKE_DMG_TEST_FAIL )); then
    if [[ "$MAKE_DMG_TEST_FAIL" == always && ! -f "$state/holder" ]]; then
      sleep 600 < "$mount/.background/background.png" > /dev/null 2>&1 &
      echo "$!" > "$state/holder"
    fi
    echo "hdiutil: stand-in detach failure $call" >&2
    exit 16
  fi
fi
exec /usr/bin/hdiutil "$@"
EOF
cat > "$STUBS/osascript" <<'EOF'
#!/bin/sh
cat > /dev/null
EOF
chmod +x "$STUBS/hdiutil" "$STUBS/osascript"

echo "==> Making the stand-in app"
APP="$TMP_DIR/app/$APP_NAME.app"
INFO="$APP/Contents/Info.plist"
mkdir -p "$APP/Contents/MacOS"
cp /usr/bin/true "$APP/Contents/MacOS/$APP_NAME"
$PLIST -c "Add :CFBundleExecutable string $APP_NAME" "$INFO" > /dev/null
$PLIST -c "Add :CFBundleName string $APP_NAME" "$INFO"
$PLIST -c "Add :CFBundlePackageType string APPL" "$INFO"
$PLIST -c "Add :CFBundleShortVersionString string $SHORT" "$INFO"

# Run make-dmg.sh, named $1 in the logs, with MAKE_DMG_TEST_FAIL=$2,
# MAKE_DMG_TEST_CREATE_FAILS=$3 and MAKE_DMG_TEST_CREATE_SLEEP=$4. Sets STATE
# to the stand-in's state directory, OUT to the DMG, LOG to the log, STATUS
# to the exit status and MOUNT to the volume's mount point.
run_make_dmg() {
  local name="$1" start="$SECONDS"
  STATE="$TMP_DIR/state-$name"
  OUT="$TMP_DIR/$name.dmg"
  LOG="$TMP_DIR/$name.log"
  echo "==> make-dmg.sh with $3 creates failing after $4 s and detach failing: $2 ($name)"
  mkdir -p "$STATE"
  STATUS=0
  PATH="$STUBS:$PATH" MAKE_DMG_TEST_STATE="$STATE" MAKE_DMG_TEST_FAIL="$2" \
    MAKE_DMG_TEST_CREATE_FAILS="$3" MAKE_DMG_TEST_CREATE_SLEEP="$4" \
    "$MAKE_DMG" --out "$OUT" "$APP" > "$LOG" 2>&1 || STATUS=$?
  echo "    exited $STATUS after $((SECONDS - start)) s"
  MOUNT=""
  if [[ -f "$STATE/mounts" ]]; then MOUNT="$(head -1 "$STATE/mounts")"; fi
  if [[ -n "$KEEP" ]]; then
    mkdir -p "$KEEP"
    cp "$LOG" "$KEEP/"
  fi
}

show_log() {
  sed 's/^/    /' "$LOG"
}

# Check that the run's image is no longer attached after release_run. With
# "detached", make-dmg.sh must have detached it itself, which is checked
# before release_run, since its forced detach would hide an image that
# make-dmg.sh left attached.
check_released() {
  local disk tries=1
  if [[ "${1:-}" == detached ]]; then
    disk="$(run_disk "$STATE")"
    # hdiutil info can list the image for a moment after a detach, longer
    # on a slow runner, so it is asked up to 5 times, 1 s apart.
    while [[ -n "$disk" ]] && (( tries < 5 )); do
      sleep 1
      tries=$((tries + 1))
      disk="$(run_disk "$STATE")"
    done
    if [[ -n "$disk" ]]; then
      fail "make-dmg.sh left the image $(cat "$STATE/image") attached as $disk"
      release_run "$STATE"
      return
    fi
  fi
  release_run "$STATE"
  disk="$(run_disk "$STATE")"
  if [[ ! -f "$STATE/image" ]]; then
    fail "make-dmg.sh attached no image"
  elif [[ -n "$disk" ]]; then
    fail "the image $(cat "$STATE/image") is still attached as $disk after $RELEASE_ATTEMPTS forced detaches"
    if [[ -f "$STATE/detach.out" ]]; then
      echo "    the last one printed:"
      sed 's/^/      /' "$STATE/detach.out"
    fi
  elif [[ -n "$MOUNT" && -d "$MOUNT" ]]; then
    fail "$MOUNT is still mounted"
  else
    pass "the image is detached and $MOUNT is gone"
  fi
}

# --- the first two creates fail after 16 s each, detach fails for 10 s ------------

# The two failed creates take longer than the whole retry would if it were
# timed rather than counted (30 s), as a create can take 20 s on a hosted
# runner.
run_make_dmg retry 10 2 16
if [[ $STATUS -eq 0 ]]; then
  pass "make-dmg.sh exited 0"
else
  fail "make-dmg.sh exited $STATUS; log:"
  show_log
fi
# Each failed create is logged with its error on the line after it.
CREATE_ERRORS="$( (grep -A1 'create attempt [0-9]* failed' "$LOG" || true) \
  | grep -c '^ *hdiutil: stand-in create failure [12]$' || true)"
if [[ "$(grep -c 'create attempt [0-9]* failed' "$LOG" || true)" == 2 \
    && "$CREATE_ERRORS" == 2 ]]; then
  pass "it retried the create and logged the error of both failed attempts"
else
  fail "it did not retry the create with the error of each failed attempt; log:"
  show_log
fi
if grep -q "stand-in detach failure 1$" "$LOG" && ! grep -q "open files on" "$LOG"; then
  pass "it retried and detached without -force: $(grep -c 'detach attempt [0-9]* failed' "$LOG") failed attempts"
else
  fail "it did not retry and detach without -force; log:"
  show_log
fi
if [[ -f "$OUT" ]]; then
  mkdir -p "$TMP_DIR/mnt"
  "$REAL_HDIUTIL" attach -readonly -nobrowse -noverify -noautoopen \
    -mountpoint "$TMP_DIR/mnt" "$OUT" > /dev/null
  if [[ -d "$TMP_DIR/mnt/$APP_NAME.app" && -f "$TMP_DIR/mnt/.metadata_never_index" ]]; then
    pass "the DMG holds $APP_NAME.app and .metadata_never_index"
  else
    fail "the DMG holds"$'\n'"$(ls -a "$TMP_DIR/mnt")"
  fi
  # By its disk, as make-dmg.sh detaches, since a detach can unmount the
  # volume and still fail to eject the disk.
  RESULT_DISK="$(image_disk "$OUT")"
  if ! "$REAL_HDIUTIL" detach "$RESULT_DISK" > /dev/null 2>&1; then
    "$REAL_HDIUTIL" detach "$RESULT_DISK" -force > /dev/null 2>&1 || true
  fi
  if [[ -n "$(image_disk "$OUT")" ]]; then
    fail "could not detach the DMG $OUT, attached as $RESULT_DISK"
  fi
  rmdir "$TMP_DIR/mnt" 2>/dev/null || true
else
  fail "no DMG at $OUT"
fi
check_released detached

# --- the first detach unmounts the volume but leaves the disk attached ------------

run_make_dmg half half 0 0
if [[ $STATUS -eq 0 ]]; then
  pass "make-dmg.sh exited 0"
else
  fail "make-dmg.sh exited $STATUS; log:"
  show_log
fi
if [[ "$(grep -c 'detach attempt [0-9]* failed' "$LOG" || true)" == 1 ]] \
    && grep -q "couldn't eject .* - Resource busy" "$LOG" \
    && ! grep -q "forced detach" "$LOG"; then
  pass "after the half-finished detach, the next one detached the disk without -force"
else
  fail "it did not detach the disk the half-finished detach left attached; log:"
  show_log
fi
check_released detached

# --- detach always fails ----------------------------------------------------------

run_make_dmg always always 0 0
if [[ $STATUS -ne 0 ]]; then
  pass "make-dmg.sh exited $STATUS"
else
  fail "make-dmg.sh exited 0; log:"
  show_log
fi
# The forced detach follows the failed attempts the log counts.
ATTEMPTS="$(grep -c 'detach attempt [0-9]* failed' "$LOG" || true)"
FORCED="$( (grep -A1 'forced detach failed:' "$LOG" || true) | tail -1 | sed 's/^ *//')"
if [[ "$FORCED" == "hdiutil: stand-in detach failure $((ATTEMPTS + 1))" ]]; then
  pass "the log has the error of the forced detach after $ATTEMPTS attempts: $FORCED"
else
  fail "the log lacks the error of the forced detach after $ATTEMPTS attempts; log:"
  show_log
fi
HOLDER=""
if [[ -f "$STATE/holder" ]]; then HOLDER="$(cat "$STATE/holder")"; fi
if [[ -n "$HOLDER" ]] && grep -A100 "open files on $MOUNT (lsof +D as " "$LOG" \
    | grep -F "$MOUNT/.background/background.png" | grep -qw "$HOLDER"; then
  pass "the log has lsof's line for the file pid $HOLDER holds open on $MOUNT"
else
  fail "the log lacks lsof's line for the file pid ${HOLDER:-(none)} holds open on ${MOUNT:-(none)}; log:"
  show_log
fi
check_released

# --- every create fails -----------------------------------------------------------

run_make_dmg create-fails 0 6 0
if [[ $STATUS -ne 0 ]]; then
  pass "make-dmg.sh exited $STATUS"
else
  fail "make-dmg.sh exited 0; log:"
  show_log
fi
CREATES=0
if [[ -f "$STATE/creates" ]]; then CREATES="$(wc -l < "$STATE/creates" | tr -d ' ')"; fi
# Each failed attempt is followed by what hdiutil info lists, whose first
# line names the framework.
INFOS="$(grep -c '^ *framework *:' "$LOG" || true)"
if [[ "$CREATES" == 6 && "$INFOS" == 6 ]] \
    && grep -q '^ *hdiutil: stand-in create failure 6$' "$LOG" \
    && grep -q '^error: could not create ' "$LOG"; then
  pass "it gave up after 6 creates with the last error, hdiutil info of each and \"could not create\""
else
  fail "it did not give up after 6 creates ($CREATES) with the last error, hdiutil info of each ($INFOS) and \"could not create\"; log:"
  show_log
fi
if [[ -f "$STATE/image" ]]; then
  fail "make-dmg.sh attached the image $(cat "$STATE/image") without a create"
  release_run "$STATE"
fi

if [[ $FAILED -ne 0 ]]; then
  echo "==> FAILED"
  exit 1
fi
echo "==> Passed"
