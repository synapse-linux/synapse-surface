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
chmod 755 "$root/bin/provider" "$root/bin/control" "$root/bin/synapse-workspaces"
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

"$binary" --version | grep -Fqx 'synapse-surface 0.1.0-alpha.6'
"$binary" status --format json | python -c 'import json,sys;j=json.load(sys.stdin);assert j["schema"]=="synapse.surface/v1" and j["provider"]=="test-provider" and j["state"]=="hidden"'
first=$("$binary" swipe down --format json)
printf '%s' "$first" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="half" and j["action"]=="show-half"'
grep -Fqx SHOW_HALF "$SURFACE_TEST_CALLS"
second=$("$binary" swipe down --format json)
printf '%s' "$second" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="full" and j["action"]=="expand-full"'
grep -Fqx SHOW_FULL "$SURFACE_TEST_CALLS"
third=$("$binary" swipe up --format json)
printf '%s' "$third" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="hidden" and j["action"]=="hide"'
grep -Fqx HIDE "$SURFACE_TEST_CALLS"
fourth=$("$binary" swipe up --format json)
printf '%s' "$fourth" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="hidden" and j["action"]=="overview-unavailable" and j["overviewAvailable"] is False'
control_count=$(wc -l <"$SURFACE_TEST_CALLS")
: >"$SURFACE_TEST_OVERVIEW_MARKER"
dismissed=$("$binary" swipe down --format json)
printf '%s' "$dismissed" | python -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="hidden" and j["action"]=="overview-hide" and j["overviewAvailable"] is True'
[[ ! -e $SURFACE_TEST_OVERVIEW_MARKER ]]
[[ $(wc -l <"$SURFACE_TEST_CALLS") == "$control_count" ]]
SURFACE_TEST_OVERVIEW_SHOW=1 "$binary" swipe up --format json \
  | python -c 'import json,sys;j=json.load(sys.stdin);assert j["action"]=="overview" and j["overviewAvailable"] is True'
[[ $(stat -c %a "$SYNAPSE_SURFACE_RUNTIME_DIR") == 700 ]]
[[ $(stat -c %a "$SYNAPSE_SURFACE_RUNTIME_DIR/state") == 600 ]]
expect_fail "$binary" swipe left
expect_fail "$binary" status --format yaml
printf '{bad' >"$root/bad.json"; chmod 600 "$root/bad.json"
SYNAPSE_SURFACE_PROVIDER="$root/bad.json" expect_fail "$binary" status
ln -s "$root/provider.json" "$root/provider-link.json"
SYNAPSE_SURFACE_PROVIDER="$root/provider-link.json" expect_fail "$binary" status
python "$(dirname "$0")/provider_contract.py" "$binary"
if grep -Eq 'synapse-harness|/usr/bin/herdr|org\.synapse\.Surface\.Herdr' "$(dirname "$0")/../src/synapse_surface.c"; then
  echo 'broker source must not name the current terminal provider' >&2
  exit 1
fi

echo 'synapse-surface tests: PASS'
