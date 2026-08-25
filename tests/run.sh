#!/usr/bin/env bash
set -euo pipefail

binary=${1:?binary path required}
root=$(mktemp -d)
provider_pid=
cleanup() {
  if [[ -f $root/provider.pid ]]; then provider_pid=$(<"$root/provider.pid"); kill "$provider_pid" 2>/dev/null || true; fi
  rm -rf "$root"
}
trap cleanup EXIT

mkdir -p "$root/runtime" "$root/bin"
chmod 700 "$root/runtime"
cat >"$root/bin/provider" <<'SH'
#!/usr/bin/env bash
set -eu
: >"$SURFACE_TEST_MARKER"
echo $$ >"$SURFACE_TEST_PID"
exec sleep 30
SH
cat >"$root/bin/hyprctl" <<'SH'
#!/usr/bin/env bash
set -eu
if [[ ${1-} == clients && ${2-} == -j ]]; then
  if [[ -e $SURFACE_TEST_MARKER ]]; then
    printf '[{"class":"test.Provider","workspace":{"name":"special:synapse-drawer"},"floating":false,"monitor":0}]\n'
  else
    printf '[]\n'
  fi
  exit 0
fi
if [[ ${1-} == monitors && ${2-} == -j ]]; then
  printf '[{"id":0,"x":0,"y":0,"width":2304,"height":1440,"scale":1.5,"transform":0}]\n'
  exit 0
fi
if [[ ${1-} == dispatch ]]; then
  printf '%s|%s\n' "${2-}" "${3-}" >>"$SURFACE_TEST_CALLS"
  exit 0
fi
exit 2
SH
chmod 755 "$root/bin/provider" "$root/bin/hyprctl"
cat >"$root/provider.json" <<JSON
{"schema":"synapse.surface.provider/v1","id":"test-provider","desktopId":"test.Provider","windowClass":"test.Provider","argv":["$root/bin/provider"]}
JSON
chmod 600 "$root/provider.json"

export PATH="$root/bin:/usr/bin"
export XDG_RUNTIME_DIR="$root/runtime"
export SYNAPSE_SURFACE_RUNTIME_DIR="$root/runtime/surface"
export SYNAPSE_SURFACE_PROVIDER="$root/provider.json"
export SYNAPSE_SURFACE_HYPRCTL="$root/bin/hyprctl"
export SURFACE_TEST_MARKER="$root/provider.marker"
export SURFACE_TEST_PID="$root/provider.pid"
export SURFACE_TEST_CALLS="$root/calls"

expect_fail() { if "$@" >/dev/null 2>&1; then echo "expected failure: $*" >&2; exit 1; fi; }

"$binary" --version | grep -Fqx 'synapse-surface 0.1.0-alpha.2'
"$binary" status --format json | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.surface/v1" and j["provider"]=="test-provider" and j["state"]=="hidden"'
first=$("$binary" swipe down --format json)
printf '%s' "$first" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="half" and j["action"]=="show-half"'
[[ -e $SURFACE_TEST_MARKER ]]
grep -Fqx 'togglespecialworkspace|synapse-drawer' "$SURFACE_TEST_CALLS"
grep -Fqx 'togglefloating|class:^(test\.Provider)$' "$SURFACE_TEST_CALLS"
grep -Fqx 'resizeactive|exact 1536 480' "$SURFACE_TEST_CALLS"
grep -Fqx 'moveactive|exact 0 0' "$SURFACE_TEST_CALLS"
second=$("$binary" swipe down --format json)
printf '%s' "$second" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="full" and j["action"]=="expand-full"'
grep -Fqx 'fullscreen|1' "$SURFACE_TEST_CALLS"
third=$("$binary" swipe up --format json)
printf '%s' "$third" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="hidden" and j["action"]=="hide"'
grep -Fqx 'fullscreen|0' "$SURFACE_TEST_CALLS"
fourth=$("$binary" swipe up --format json)
printf '%s' "$fourth" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="hidden" and j["action"]=="overview-unavailable" and j["overviewAvailable"] is False'
[[ $(stat -c %a "$SYNAPSE_SURFACE_RUNTIME_DIR") == 700 ]]
[[ $(stat -c %a "$SYNAPSE_SURFACE_RUNTIME_DIR/state") == 600 ]]
expect_fail "$binary" swipe left
expect_fail "$binary" status --format yaml
printf '{bad' >"$root/bad.json"; chmod 600 "$root/bad.json"
SYNAPSE_SURFACE_PROVIDER="$root/bad.json" expect_fail "$binary" status
ln -s "$root/provider.json" "$root/provider-link.json"
SYNAPSE_SURFACE_PROVIDER="$root/provider-link.json" expect_fail "$binary" status
python -m json.tool "$(dirname "$0")/../data/provider.json" >/dev/null
if grep -q 'synapse-harness' "$(dirname "$0")/../src/synapse_surface.c"; then
  echo 'broker source must not name the current Harness provider' >&2
  exit 1
fi

echo 'synapse-surface tests: PASS'
