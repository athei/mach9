#!/usr/bin/env bash
#
# Test that no macOS helper of an ended game stays, so that Launch Services
# drops the app's entry and the Dock shows its menu
# (launcher/app/src/leftovers.rs), with the real launcher in a stand-in app.
#
# Usage:
#   launcher/scripts/test-leftovers.sh [--engine <dir>] [--keep <dir>]
#
# The stand-in app has a bundle identifier, a home directory and a stand-in
# for wine of its own, so Mach9.app, its games and its prefix are not
# touched. The stand-in starts a real XPC service of macOS, as frameworks do
# in a game, and a session process that outlives the game by 2 s, as the
# wineserver does. The script starts the app through Launch Services and
# checks that
#   - the helper of a running game stays while a second game starts, runs and
#     ends, and the second game's log pump does not wait for the first game;
#   - after both have ended, the app has no entry in Launch Services, and no
#     helper and no log pump is left;
#   - the same holds after a SIGTERM to the log pump, as Force Quit sends it,
#     which also ends the game.
#
# These parts pass with a launcher that ends no helpers too, when macOS ends
# them itself. What macOS leaves behind comes from smoke/glstats.c on the
# engine's Mesa, and nothing simpler is known to do it. So with --engine, a
# Wine tree bin/bundle-wine.sh wrote, on a Mac with a Metal 4 GPU, it also
# checks that
#   - the log pump ends the helper glstats leaves, and says so in the log;
#   - the next start of the app ends the helper that a version without this
#     cleanup left: an app with the same bundle identifier that only runs
#     glstats. Its helper and its entry stay for 10 s before that, which
#     shows that the test can fail.
# glstats leaves a helper only in some runs, so each of the two gets up to
# TRIES runs of it. A helper that is left and not ended fails the test. When
# no run left one, the script says that it skips the part, as it does for
# both without --engine.
#
# It needs a login session, since Launch Services starts no app without one:
# elsewhere it prints SKIP, on GitHub Actions as a warning of the run, and
# exits 0. It opens no window and does not take the focus.
#
# --keep <dir> copies the log of each start into <dir>.
#
# Needs the Xcode command line tools and cargo. About 30 s, and 2 to 4
# minutes with --engine.

set -euo pipefail

source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

KEEP=""
ENGINE=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --engine) ENGINE="${2:?--engine needs a directory}"; shift 2 ;;
    --keep) KEEP="${2:?--keep needs a directory}"; shift 2 ;;
    -h|--help) usage 0 ;;
    *) usage ;;
  esac
done

require_macos

# Say that something is not tested, where a reader of a CI run sees it.
skip() {
  echo "SKIP: $*"
  if [[ -n "${GITHUB_ACTIONS:-}" ]]; then
    echo "::warning title=test-leftovers.sh::skipped: $*"
  fi
}

SESSION_TYPE="$(launchctl managername)"
if [[ "$SESSION_TYPE" != Aqua ]]; then
  skip "no login session (launchctl managername: $SESSION_TYPE), so Launch Services starts no app"
  exit 0
fi
if [[ -n "$ENGINE" ]]; then
  ENGINE="$(cd "$ENGINE" && pwd -P)"
  [[ -f "$ENGINE/lib/external/libEGL.1.dylib" ]] || die "$ENGINE has no lib/external/libEGL.1.dylib"
fi

# The cleanup deletes this directory and kills what runs from it, so each step
# is checked, and the trap comes after that. In one nested command a failed
# mktemp would go unseen: `cd ""` succeeds in bash 3.2 and stays in the current
# directory.
# The path is also part of the patterns for pkill and pgrep, which are regular
# expressions, so only characters that match themselves there are taken, and
# the dot, which matches itself too.
check_plain() {
  case "$1" in
    ''|*[!A-Za-z0-9/._-]*) die "the temporary directory '$1' has characters other than A-Z a-z 0-9 / . _ -" ;;
  esac
}
TMP_ROOT="$(cd "${TMPDIR:-/tmp}" && pwd -P)" || die "no temporary directory ${TMPDIR:-/tmp}"
check_plain "$TMP_ROOT"
MADE="$(mktemp -d "$TMP_ROOT/leftovers.XXXXXX")" || die "mktemp made no directory in $TMP_ROOT"
[[ -n "$MADE" && -d "$MADE" ]] || die "mktemp made no directory in $TMP_ROOT"
TMP="$(cd "$MADE" && pwd -P)" || die "cannot enter $MADE"
[[ "$TMP" == "$TMP_ROOT"/leftovers.?????? ]] || die "'$TMP' is not the directory mktemp made in $TMP_ROOT"
check_plain "$TMP"
NAME="LeftoversTest$$"
BUNDLE_ID="app.mach9.test.leftovers$$"
APP="$TMP/$NAME.app"
SUPPORT="$TMP/home/Library/Application Support/$BUNDLE_ID"
LOG="$SUPPORT/gamelauncher.log"
LAUNCHER=""
LSREGISTER=/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister

# Every process of the test runs from $TMP, apart from the helpers. What a
# failed test left of those is ended by a start of the launcher, which stops
# at the executable that does not exist. It comes once the killed processes
# are gone, up to 5 s later, since a live one protects its helpers.
cleanup() {
  local status=$? i
  if (( status != 0 )) && [[ -f "$LOG" ]]; then
    echo "--- the log of the last start:"
    cat "$LOG"
  fi
  pkill -KILL -f "^$TMP/" || true
  for (( i = 0; i < 50; i++ )); do
    pgrep -f "^$TMP/" >/dev/null || break
    sleep 0.1
  done
  if [[ -x "$LAUNCHER" ]]; then
    HOME="$TMP/home" "$LAUNCHER" --config "executable=$TMP/none.exe" >/dev/null 2>&1 || true
  fi
  "$LSREGISTER" -u "$APP" || true
  if [[ -d "$TMP/older" ]]; then "$LSREGISTER" -u "$TMP/older/$NAME.app" || true; fi
  rm -rf "$TMP"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# --- the stand-in app -----------------------------------------------------------

echo "==> Building the launcher and the stand-ins"
(cd "$REPO_ROOT" && env -u SPARKLE_DIR cargo build --locked --quiet -p gamelauncher)
TARGET_DIR="${CARGO_TARGET_DIR:-$REPO_ROOT/target}"

WINE_BIN="$APP/Contents/Resources/wine/bin"
mkdir -p "$APP/Contents/MacOS" "$WINE_BIN" "$SUPPORT"
# Under the name of the test, so that nothing takes it for a running game.
LAUNCHER="$APP/Contents/MacOS/$NAME"
cp "$TARGET_DIR/debug/gamelauncher" "$LAUNCHER"
write_info() { # <app>
  cat >"$1/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleIdentifier</key><string>$BUNDLE_ID</string>
  <key>CFBundleName</key><string>$NAME</string>
  <key>CFBundleExecutable</key><string>$NAME</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>LSUIElement</key><true/>
</dict>
</plist>
EOF
}
write_info "$APP"

# Wine. "wine reg add ..." does nothing. "wine Game.exe" runs in the game's
# directory: with a file `command` there it runs the program named in its
# lines, one argument each, as a child; otherwise it starts a helper, writes
# its own pid and the helper's to `pids` and waits for a file `end`. Either
# way it leaves a session process behind for 2 s. "--older <program> ..." is
# the older version, which runs the program and exits.
cat >"$TMP/wine.c" <<'EOF'
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xpc/xpc.h>

extern char **environ;

static int run(char **args, int wait)
{
    pid_t pid;
    int status = 0;

    if (posix_spawn(&pid, args[0], NULL, NULL, args, environ)) return 1;
    return wait && (waitpid(pid, &status, 0) != pid || status);
}

/* An empty message makes launchd start the service in this process's domain,
 * which knows the services of the frameworks that are loaded. The service
 * does not answer, so its pid comes from the domain's description. */
static pid_t start_helper(void)
{
    static const char name[] = "com.apple.ColorSyncXPCAgent";
    xpc_connection_t connection = xpc_connection_create(name, NULL);
    char command[64], line[1024], status[32], service[256];
    pid_t pid = 0, found;
    FILE *domain;
    int i;

    xpc_connection_set_event_handler(connection, ^(xpc_object_t event) { (void)event; });
    xpc_connection_resume(connection);
    xpc_connection_send_message(connection, xpc_dictionary_create(NULL, NULL, 0));
    snprintf(command, sizeof(command), "/bin/launchctl print pid/%d", getpid());
    for (i = 0; i < 100 && !pid; i++)
    {
        usleep(100000);
        if (!(domain = popen(command, "r"))) return 0;
        while (fgets(line, sizeof(line), domain))
            if (sscanf(line, " %d %31s %255s", &found, status, service) == 3 && !strcmp(service, name))
                pid = found;
        pclose(domain);
    }
    return pid;
}

int main(int argc, char **argv)
{
    char *session[] = { argv[0], "--session", NULL };
    char lines[8][1024], *args[9] = { NULL };
    int i, status = 0;
    FILE *file;

    if (argc < 2 || !strcmp(argv[1], "reg")) return 0;
    if (!strcmp(argv[1], "--session")) return sleep(2);
    if (!strcmp(argv[1], "--older")) return run(argv + 2, 1);
    if ((file = fopen("command", "r")))
    {
        for (i = 0; i < 8 && fgets(lines[i], sizeof(lines[i]), file); i++)
        {
            lines[i][strcspn(lines[i], "\n")] = 0;
            args[i] = lines[i];
        }
        status = run(args, 1);
        printf("the command ended with %d\n", status);
        fflush(stdout);
    }
    else
    {
        if (!(file = fopen("pids.new", "w"))) return 1;
        fprintf(file, "%d %d\n", getpid(), start_helper());
        fclose(file);
        rename("pids.new", "pids");
        for (i = 0; i < 600 && access("end", F_OK); i++) usleep(100000);
    }
    return run(session, 0) | status;
}
EOF
xcrun clang -O1 -Wall -Werror -fblocks -Wl,-needed_framework,ColorSync -o "$WINE_BIN/wine" "$TMP/wine.c"
printf '#!/bin/sh\nexit 0\n' >"$WINE_BIN/wineserver"
chmod +x "$WINE_BIN/wineserver"

# --- driving it -----------------------------------------------------------------

# new_game <name> [<command argument>...]: a game directory.
new_game() {
  local dir="$TMP/games/$1"
  shift
  mkdir -p "$dir"
  : >"$dir/Game.exe"
  if [[ $# -gt 0 ]]; then printf '%s\n' "$@" >"$dir/command"; fi
}

# start <game>: start the app as Finder does, in the background.
start() {
  echo "    starting the game $1"
  /usr/bin/open -n -g --env "HOME=$TMP/home" "$APP" \
    --args --config "executable=$TMP/games/$1/Game.exe"
}

keep_log() {
  if [[ -n "$KEEP" && -f "$LOG" ]]; then
    mkdir -p "$KEEP"
    cp "$LOG" "$KEEP/$1.log"
  fi
}

# wait_for <seconds> <what> <command>...: until the command succeeds.
wait_for() {
  local limit="$1" what="$2" begin=$SECONDS
  shift 2
  until "$@"; do
    if (( SECONDS - begin > limit )); then
      die "$what: not within $limit s"
    fi
    sleep 0.2
  done
  echo "    $what after $((SECONDS - begin)) s"
}

runs() { ps -p "$1" >/dev/null; }
has_ended() { ! runs "$1"; }
# The entries of the app in Launch Services, running or not.
entries() { /usr/bin/lsappinfo list | grep -cF "\"$NAME\" ASN:" || true; }
has_no_entry() { [[ "$(entries)" == 0 ]]; }
pumps() { pgrep -f "^$LAUNCHER --log-pump" || true; }
has_no_pump() { [[ -z "$(pumps)" ]]; }
has_pump() { [[ -n "$(pumps)" ]]; }
has_one_pump() { [[ "$(pumps | wc -l)" -eq 1 ]]; }

# Reads GAME_PID and HELPER_PID of a game that waits.
read_pids() {
  wait_for 30 "the game $1 has its helper" test -f "$TMP/games/$1/pids"
  read -r GAME_PID HELPER_PID <"$TMP/games/$1/pids"
  (( HELPER_PID > 0 )) || die "macOS started no helper for the game $1"
  runs "$HELPER_PID" || die "the helper of the game $1 does not run"
  ! has_no_entry || die "Launch Services has no entry for the running game $1"
}

# check_quiet <log name>: nothing of the app is left, and no sweep failed.
check_quiet() {
  wait_for 15 "the app has no entry in Launch Services" has_no_entry
  has_no_pump || die "a log pump is left: $(pumps)"
  keep_log "$1"
  if grep -F 'may be left' "$LOG"; then
    die "a sweep failed"
  fi
}

echo "==> A second game beside a running one"
new_game first
new_game second
start first
read_pids first
first_helper=$HELPER_PID
start second
read_pids second
second_helper=$HELPER_PID
runs "$first_helper" || die "the start of the second game ended the first one's helper"
touch "$TMP/games/second/end"
# Its session ends after 2 s. Its pump leaves the first game to that one's.
wait_for 10 "the second game's log pump has ended" has_one_pump
runs "$first_helper" || die "the end of the second game ended the first one's helper"
touch "$TMP/games/first/end"
check_quiet two-games
if runs "$first_helper" || runs "$second_helper"; then
  die "a helper is left: $first_helper or $second_helper"
fi

echo "==> SIGTERM to the log pump"
new_game terminated
start terminated
read_pids terminated
kill -TERM "$(pumps)"
wait_for 5 "the game has ended" has_ended "$GAME_PID"
check_quiet sigterm
if runs "$HELPER_PID"; then die "the helper $HELPER_PID is left"; fi

if [[ -z "$ENGINE" ]]; then
  skip "the parts with a helper that macOS leaves behind need --engine"
  echo "test-leftovers.sh: passed without them"
  exit 0
fi

# --- with what macOS leaves behind ----------------------------------------------

xcrun clang -O2 -o "$TMP/glstats" "$REPO_ROOT/smoke/glstats.c"
GLSTATS=(/usr/bin/env -i PATH=/usr/bin:/bin "VK_DRIVER_FILES=$ENGINE/share/vulkan/icd.d"
         MESA_SHADER_CACHE_DISABLE=true "$TMP/glstats" "$ENGINE/lib/external/libEGL.1.dylib")
TRIES=3

glstats_ended() { grep -qsF 'the command ended with' "$LOG"; }
# ended_helper <text>: the pid of a helper the log names after the text.
ended_helper() { sed -n "s/.*ended macOS helpers $1 left: .*(PID \([0-9]*\)).*/\1/p" "$LOG" | tail -1; }

echo "==> The helper glstats leaves, with the log pump"
new_game glstats "${GLSTATS[@]}"
helper=""
for (( try = 1; try <= TRIES; try++ )); do
  rm -f "$LOG"
  start glstats
  wait_for 30 "the log pump runs" has_pump
  wait_for 300 "glstats has ended" glstats_ended
  check_quiet "pump-$try"
  grep -qF 'the command ended with 0' "$LOG" || die "glstats failed"
  helper="$(ended_helper 'the game')"
  if [[ -n "$helper" ]]; then break; fi
  echo "    glstats left no helper in run $try"
done
if [[ -n "$helper" ]]; then
  has_ended "$helper" || die "the helper $helper is left"
  echo "    the pump ended the helper $helper"
else
  skip "glstats left no helper in $TRIES runs, so the log pump had nothing to end"
fi

echo "==> The helper glstats leaves an older version"
OLDER="$TMP/older/$NAME.app"
mkdir -p "$OLDER/Contents/MacOS"
write_info "$OLDER"
cp "$WINE_BIN/wine" "$OLDER/Contents/MacOS/$NAME"
for (( try = 1; try <= TRIES; try++ )); do
  /usr/bin/open -n -g -W "$OLDER" --args --older "${GLSTATS[@]}"
  sleep 10
  if ! has_no_entry; then break; fi
  echo "    glstats left no helper in run $try"
done
if has_no_entry; then
  skip "glstats left no helper in $TRIES runs, so a start had nothing to end"
  echo "test-leftovers.sh: passed without that"
  exit 0
fi
echo "    the entry is still there after 10 s"
new_game next
start next
read_pids next
helper="$(ended_helper 'an earlier start')"
[[ -n "$helper" ]] || die "the start ended no helper"
has_ended "$helper" || die "the helper $helper is left"
echo "    the start ended the helper $helper"
touch "$TMP/games/next/end"
check_quiet next-start

echo "test-leftovers.sh: passed"
