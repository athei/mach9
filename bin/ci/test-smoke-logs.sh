#!/bin/bash
#
# Test the checks of smoke test logs in bin/lib/smoke-logs.sh on sample
# logs, offline, in a second.
#
# Usage:
#   bin/ci/test-smoke-logs.sh
#
# mullion_d3d12_log_problems must take the log of a d3d12.exe run on the
# dxmt-mullion tree and refuse, naming the line, one without the compatdb line
# of the tree or with another tree's, one without the +loaddll line of
# d3d12.dll, d3d12core.dll or mullionmetal.dll, and one with the +loaddll line
# of winevulkan.dll or vulkan-1.dll.
#
# complete_lines must leave out a last line without a newline, and give it
# once the rest is written.

set -euo pipefail

if [[ $# -gt 0 ]]; then
  echo "Usage: $0"
  exit 1
fi

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
TMP_DIR="$(mktemp -d -t test-smoke-logs)"
trap 'rm -rf "$TMP_DIR"' EXIT
# shellcheck source=../lib/smoke-logs.sh
. "$REPO_DIR/bin/lib/smoke-logs.sh"

FAILED=0
pass() { echo "ok:   $*"; }
fail() { echo "FAIL: $*"; FAILED=1; }

TREE="/Users/u/dist/wine/wine.app/Contents/lib/wine"
COMPATDB="compatdb:   dxgi = dxmt-mullion (from $TREE/d3d12/mullion and $TREE/dxgi/dxmt), WINE_COMPATDB line 1"
# loaded <dll>: the +loaddll line of <dll> as Wine writes it, with the
# backslashes debugstr_w doubles.
loaded() {
  printf '0024:trace:loaddll:build_module Loaded L"C:\\\\windows\\\\system32\\\\%s" at 00006FFFF7A40000: builtin\n' "$1"
}

# check <name> <want status> <want line or ""> <log line>...: run the check
# on a log of the lines and compare its status and output.
check() {
  local name="$1" want_status="$2" want_line="$3" log="$TMP_DIR/$1.log" output status=0
  shift 3
  printf '%s\n' "$@" > "$log"
  output=$(mullion_d3d12_log_problems "$log") || status=$?
  if [[ "$status" -ne "$want_status" ]]; then
    fail "$name: status $status, not $want_status; output: $output"
  elif [[ -z "$want_line" && -n "$output" ]]; then
    fail "$name: printed '$output'"
  elif [[ -n "$want_line" && "$output" != *"$want_line"* ]]; then
    fail "$name: printed '$output', not '$want_line'"
  else
    pass "$name"
  fi
}

D3D12="$(loaded d3d12.dll)"
CORE="$(loaded d3d12core.dll)"
METAL="$(loaded mullionmetal.dll)"
WORKS="wine-build smoke test: x86_64 d3d12 works on Apple M4"

check passes 0 "" "$COMPATDB" "$METAL" "$D3D12" "$CORE" "$WORKS"
check "passes on a name in capitals" 0 "" "$COMPATDB" "$METAL" "$(loaded D3D12.dll)" "$CORE"
check "refuses the built-in dxmt tree" 1 "no compatdb line" \
  "compatdb:   dxgi = dxmt-vkd3d (from $TREE/dxgi/dxmt), built-in" "$METAL" "$D3D12" "$CORE"
check "refuses a rule for another tree" 1 "no compatdb line" \
  "compatdb:   dxgi = dxmt-vkd3d (from $TREE/dxgi/dxmt), WINE_COMPATDB line 1" "$METAL" "$D3D12" "$CORE"
check "refuses a run without d3d12.dll" 1 "no +loaddll line of d3d12.dll" \
  "$COMPATDB" "$METAL" "$CORE"
check "takes the dot of a name as a dot" 1 "no +loaddll line of d3d12.dll" \
  "$COMPATDB" "$METAL" "$(loaded d3d12xdll)" "$CORE"
check "refuses a run without d3d12core.dll" 1 "no +loaddll line of d3d12core.dll" \
  "$COMPATDB" "$METAL" "$D3D12"
check "refuses a run without mullionmetal.dll" 1 "no +loaddll line of mullionmetal.dll" \
  "$COMPATDB" "$D3D12" "$CORE"
check "refuses winevulkan.dll" 1 "a +loaddll line of winevulkan.dll, which only vkd3d-proton loads: 0024:trace" \
  "$COMPATDB" "$METAL" "$D3D12" "$CORE" "$(loaded winevulkan.dll)"
check "refuses vulkan-1.dll" 1 "a +loaddll line of vulkan-1.dll" \
  "$COMPATDB" "$METAL" "$D3D12" "$CORE" "$(loaded vulkan-1.dll)"

# A line written in two parts, as a running program's unbuffered output can be.
LOG="$TMP_DIR/two-parts.log"
printf 'first\r\nchange 1: current 1x1@60, registry' > "$LOG"
output=$(complete_lines "$LOG")
if [[ "$output" == $'first\r' ]]; then
  pass "leaves out an unfinished line"
else
  fail "leaves out an unfinished line: printed '$output'"
fi
printf ' 2x2@60\r\n' >> "$LOG"
output=$(complete_lines "$LOG")
if [[ "$output" == $'first\r\nchange 1: current 1x1@60, registry 2x2@60\r' ]]; then
  pass "gives the line once it is finished"
else
  fail "gives the line once it is finished: printed '$output'"
fi

if [[ $FAILED -ne 0 ]]; then
  echo "FAILED"
  exit 1
fi
echo "All checks passed."
