#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail

binary=${1:?binary path required}
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
mkdir -p "$root/runtime" "$root/bin"
chmod 700 "$root/runtime"
cat >"$root/bin/provider" <<'SH'
#!/usr/bin/env bash
exec sleep 30
SH
cat >"$root/bin/control" <<'SH'
#!/usr/bin/env bash
printf '%s\n' "${1-}" >>"$SURFACE_TEST_CALLS"
SH
cat >"$root/bin/synapse-workspaces" <<'SH'
#!/usr/bin/env bash
set -euo pipefail
[[ ${1-} == overview ]]
case ${2-} in
  dismiss)
    [[ -e $SURFACE_TEST_OVERVIEW_MARKER ]] || exit 1
    rm -f "$SURFACE_TEST_OVERVIEW_MARKER"
    ;;
  show)
    [[ ${SURFACE_TEST_OVERVIEW_SHOW-0} == 1 ]] || exit 3
    ;;
  *) exit 2 ;;
esac
SH
cat >"$root/bin/mock-hyprctl" <<'SH'
#!/usr/bin/env bash
set -euo pipefail
if [[ ${1-} == monitors && ${2-} == -j ]]; then
  printf '[{"id":0,"name":"eDP-1","width":2560,"height":1600,"x":0,"y":0,"scale":1.6,"reserved":[0,26,0,0],"focused":true,"activeWorkspace":{"id":2,"name":"2"}}]\n'
  exit 0
fi
if [[ ${1-} == clients && ${2-} == -j ]]; then
  if [[ -e $SURFACE_TEST_WIN_ALIVE ]]; then
    printf '[{"address":"0x55a94abbdf30","mapped":true,"floating":false,"pinned":false,"fullscreen":0,"class":"mock-win","initialClass":"mock-win"}]\n'
  else
    printf '[]\n'
  fi
  exit 0
fi
if [[ ${1-} == dispatch ]]; then
  printf '%s\n' "${2-}" >>"$SURFACE_TEST_HYPR_DISPATCH"
  printf 'ok\n'
  exit 0
fi
exit 1
SH
cat >"$root/bin/mock-win-spawn" <<'SH'
#!/usr/bin/env bash
: >"$SURFACE_TEST_WIN_ALIVE"
SH
chmod 755 "$root/bin/provider" "$root/bin/control" "$root/bin/synapse-workspaces" \
          "$root/bin/mock-hyprctl" "$root/bin/mock-win-spawn"
cat >"$root/provider.json" <<JSON
{"schema":"synapse.surface.provider/v1","kind":"terminal","id":"test-provider","desktopId":"test.Provider","argv":["$root/bin/provider"]}
JSON
chmod 600 "$root/provider.json"

export PATH="$root/bin:/usr/bin"
export XDG_RUNTIME_DIR="$root/runtime"
export SYNAPSE_SURFACE_RUNTIME_DIR="$root/runtime/surface"
export SYNAPSE_SURFACE_PROVIDER="$root/provider.json"
export SYNAPSE_SURFACE_FAKE_CONTROL="$root/bin/control"
export SURFACE_TEST_CALLS="$root/calls"
export SURFACE_TEST_OVERVIEW_MARKER="$root/overview-open"

expect_fail() { if "$@" >/dev/null 2>&1; then echo "expected failure: $*" >&2; exit 1; fi; }

"$binary" --version | grep -Fqx 'synapse-surface 0.1.0-alpha.7'
"$binary" status --format json | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.surface/v1" and j["provider"]=="test-provider" and j["state"]=="hidden"'
first=$("$binary" swipe down --format json)
printf '%s' "$first" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="half" and j["action"]=="show-half"'
grep -Fqx SHOW_HALF "$SURFACE_TEST_CALLS"
second=$("$binary" swipe down --format json)
printf '%s' "$second" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="full" and j["action"]=="expand-full"'
grep -Fqx SHOW_FULL "$SURFACE_TEST_CALLS"
third=$("$binary" swipe up --format json)
printf '%s' "$third" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="hidden" and j["action"]=="hide"'
grep -Fqx HIDE "$SURFACE_TEST_CALLS"
fourth=$("$binary" swipe up --format json)
printf '%s' "$fourth" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="hidden" and j["action"]=="overview-unavailable" and j["overviewAvailable"] is False'
control_count=$(wc -l <"$SURFACE_TEST_CALLS")
: >"$SURFACE_TEST_OVERVIEW_MARKER"
dismissed=$("$binary" swipe down --format json)
printf '%s' "$dismissed" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="hidden" and j["action"]=="overview-hide" and j["overviewAvailable"] is True'
[[ ! -e $SURFACE_TEST_OVERVIEW_MARKER ]]
[[ $(wc -l <"$SURFACE_TEST_CALLS") == "$control_count" ]]
SURFACE_TEST_OVERVIEW_SHOW=1 "$binary" swipe up --format json \
  | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["action"]=="overview" and j["overviewAvailable"] is True'
[[ $(stat -c %a "$SYNAPSE_SURFACE_RUNTIME_DIR") == 700 ]]
[[ $(stat -c %a "$SYNAPSE_SURFACE_RUNTIME_DIR/state") == 600 ]]

# Verify native Wayland window provider lifecycle (spawn -> half -> full -> hide -> restore)
unset SYNAPSE_SURFACE_FAKE_CONTROL
export SYNAPSE_SURFACE_HYPRCTL="$root/bin/mock-hyprctl"
export SURFACE_TEST_HYPR_DISPATCH="$root/hypr-dispatch.log"
export SURFACE_TEST_WIN_ALIVE="$root/win-alive"
rm -f "$SURFACE_TEST_WIN_ALIVE" "$SURFACE_TEST_HYPR_DISPATCH" "$SYNAPSE_SURFACE_RUNTIME_DIR/state"
cat >"$root/win-provider.json" <<JSON
{"schema":"synapse.surface.provider/v1","kind":"window","id":"mock-win","desktopId":"mock-win.desktop","windowClass":"mock-win","argv":["$root/bin/mock-win-spawn"]}
JSON
chmod 600 "$root/win-provider.json"
export SYNAPSE_SURFACE_PROVIDER="$root/win-provider.json"

w1=$("$binary" swipe down --format json)
printf '%s' "$w1" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="half" and j["action"]=="show-half"'
grep -Fq 'hl.dsp.window.resize({ x = 1600, y = 487, relative = false, window = "address:0x55a94abbdf30" })' "$SURFACE_TEST_HYPR_DISPATCH"
grep -Fq 'hl.dsp.window.move({ x = 0, y = 26, relative = false, window = "address:0x55a94abbdf30" })' "$SURFACE_TEST_HYPR_DISPATCH"

w2=$("$binary" swipe down --format json)
printf '%s' "$w2" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="full" and j["action"]=="expand-full"'
grep -Fq 'hl.dsp.window.resize({ x = 1600, y = 974, relative = false, window = "address:0x55a94abbdf30" })' "$SURFACE_TEST_HYPR_DISPATCH"

w3=$("$binary" swipe up --format json)
printf '%s' "$w3" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="hidden" and j["action"]=="hide"'
grep -Fq 'hl.dsp.window.move({ workspace = "special:synapse-surface", follow = false, window = "address:0x55a94abbdf30" })' "$SURFACE_TEST_HYPR_DISPATCH"

wr=$("$binary" restore --format json)
printf '%s' "$wr" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="hidden" and j["action"]=="restore"'
grep -Fq 'hl.dsp.window.float({ action = "unset", window = "address:0x55a94abbdf30" })' "$SURFACE_TEST_HYPR_DISPATCH"
grep -Fq 'hl.dsp.window.move({ workspace = "2", follow = false, window = "address:0x55a94abbdf30" })' "$SURFACE_TEST_HYPR_DISPATCH"

expect_fail "$binary" swipe left
expect_fail "$binary" status --format yaml
printf '{bad' >"$root/bad.json"; chmod 600 "$root/bad.json"
SYNAPSE_SURFACE_PROVIDER="$root/bad.json" expect_fail "$binary" status
ln -s "$root/provider.json" "$root/provider-link.json"
SYNAPSE_SURFACE_PROVIDER="$root/provider-link.json" expect_fail "$binary" status
python3 "$(dirname "$0")/provider_contract.py" "$binary"
if grep -Eq 'synapse-harness|/usr/bin/herdr|herdr-app|org\.synapse\.Surface\.Herdr' "$(dirname "$0")/../src/synapse_surface.c"; then
  echo 'broker source must not name the current provider' >&2
  exit 1
fi

echo 'synapse-surface tests: PASS'
