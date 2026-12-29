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
#!/usr/bin/env python3
import json
import os
from pathlib import Path
import re
import sys

alive_path = Path(os.environ.get("SURFACE_TEST_WIN_ALIVE", ""))
state_path = Path(os.environ.get("SURFACE_TEST_WIN_STATE", ""))
auth_path = Path(os.environ.get("SURFACE_TEST_AUTH_ALIVE", ""))
log_path = Path(os.environ.get("SURFACE_TEST_HYPR_DISPATCH", ""))

def load_state():
    if state_path.is_file():
        return json.loads(state_path.read_text(encoding="utf-8"))
    return {"floating": False, "pinned": False, "workspace": "2", "w": 1200, "h": 700,
            "auth_floating": True, "auth_pinned": False}

def save_state(st):
    if str(state_path):
        state_path.write_text(json.dumps(st), encoding="utf-8")

args = sys.argv[1:]
if args == ["monitors", "-j"]:
    print('[{"id":0,"name":"eDP-1","width":2560,"height":1600,"x":0,"y":0,"scale":1.6,"reserved":[0,26,0,0],"focused":true,"activeWorkspace":{"id":2,"name":"2"}}]')
    raise SystemExit(0)

if args == ["clients", "-j"]:
    clients = []
    st = load_state()
    if alive_path.is_file():
        clients.append({
            "address": "0x55a94abbdf30",
            "mapped": True,
            "floating": st["floating"],
            "pinned": st["pinned"],
            "fullscreen": 0,
            "class": "mock-win",
            "initialClass": "mock-win",
            "workspace": {"name": st["workspace"]},
            "size": [st["w"], st["h"]],
        })
    if str(auth_path) and auth_path.is_file():
        clients.append({
            "address": "0x55a94ab00001",
            "mapped": True,
            "floating": st["auth_floating"],
            "pinned": st["auth_pinned"],
            "fullscreen": 0,
            "class": "hyprpolkitagent",
            "initialClass": "hyprpolkitagent",
            "workspace": {"name": "2"},
            "size": [520, 448],
        })
    print(json.dumps(clients))
    raise SystemExit(0)

if len(args) >= 2 and args[0] == "dispatch":
    expr = args[1]
    if str(log_path):
        with log_path.open("a", encoding="utf-8") as fh:
            fh.write(expr + "\n")
    st = load_state()
    is_auth = "0x55a94ab00001" in expr
    # Faithfully model Hyprland 0.57 Lua semantics:
    # action="on"/"off" sets floating idempotently; unknown actions like "set"/"unset" toggle!
    if "hl.dsp.window.float(" in expr:
        m = re.search(r'action\s*=\s*"([^"]+)"', expr)
        act = m.group(1) if m else "toggle"
        key_f = "auth_floating" if is_auth else "floating"
        key_p = "auth_pinned" if is_auth else "pinned"
        if act == "on":
            st[key_f] = True
        elif act == "off":
            st[key_f] = False
            st[key_p] = False
        else:
            st[key_f] = not st[key_f]
            if not st[key_f]:
                st[key_p] = False
    elif "hl.dsp.window.pin(" in expr:
        key_f = "auth_floating" if is_auth else "floating"
        key_p = "auth_pinned" if is_auth else "pinned"
        if not st[key_f]:
            print("warning: Window does not qualify to be pinned")
            save_state(st)
            raise SystemExit(0)
        st[key_p] = not st[key_p]
    elif "hl.dsp.window.move(" in expr and "workspace =" in expr and not is_auth:
        m = re.search(r'workspace\s*=\s*"([^"]+)"', expr)
        if m:
            st["workspace"] = m.group(1)
    elif "hl.dsp.window.resize(" in expr and not is_auth:
        mx = re.search(r'x\s*=\s*(\d+)', expr)
        my = re.search(r'y\s*=\s*(\d+)', expr)
        if mx and my:
            st["w"] = int(mx.group(1))
            st["h"] = int(my.group(1))
    save_state(st)
    print("ok")
    raise SystemExit(0)

raise SystemExit(1)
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
export SURFACE_TEST_WIN_STATE="$root/win-state.json"
export SURFACE_TEST_AUTH_ALIVE="$root/auth-alive"
rm -f "$SURFACE_TEST_WIN_ALIVE" "$SURFACE_TEST_WIN_STATE" "$SURFACE_TEST_AUTH_ALIVE" "$SURFACE_TEST_HYPR_DISPATCH" "$SYNAPSE_SURFACE_RUNTIME_DIR/state"
cat >"$root/win-provider.json" <<JSON
{"schema":"synapse.surface.provider/v1","kind":"window","id":"mock-win","desktopId":"mock-win.desktop","windowClass":"mock-win","argv":["$root/bin/mock-win-spawn"]}
JSON
chmod 600 "$root/win-provider.json"
export SYNAPSE_SURFACE_PROVIDER="$root/win-provider.json"

w1=$("$binary" swipe down --format json)
printf '%s' "$w1" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="half" and j["action"]=="show-half"'
python3 -c 'import json,os;st=json.load(open(os.environ["SURFACE_TEST_WIN_STATE"]));assert st["floating"] is True and st["pinned"] is True and st["h"]==487, st'
grep -Fq 'hl.dsp.window.resize({ x = 1600, y = 487, relative = false, window = "address:0x55a94abbdf30" })' "$SURFACE_TEST_HYPR_DISPATCH"
grep -Fq 'hl.dsp.window.move({ x = 0, y = 26, relative = false, window = "address:0x55a94abbdf30" })' "$SURFACE_TEST_HYPR_DISPATCH"

# Simulate active polkit password dialog while expanding double-slide to full overlay
: >"$SURFACE_TEST_AUTH_ALIVE"
w2=$("$binary" swipe down --format json)
printf '%s' "$w2" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="full" and j["action"]=="expand-full"'
python3 -c 'import json,os;st=json.load(open(os.environ["SURFACE_TEST_WIN_STATE"]));assert st["floating"] is True and st["pinned"] is True and st["h"]==974 and st["auth_pinned"] is True, st'
grep -Fq 'hl.dsp.window.resize({ x = 1600, y = 974, relative = false, window = "address:0x55a94abbdf30" })' "$SURFACE_TEST_HYPR_DISPATCH"
grep -Fq 'hl.dsp.window.alter_zorder({ mode = "top", window = "address:0x55a94ab00001" })' "$SURFACE_TEST_HYPR_DISPATCH"
rm -f "$SURFACE_TEST_AUTH_ALIVE"

w3=$("$binary" swipe up --format json)
printf '%s' "$w3" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="hidden" and j["action"]=="hide"'
python3 -c 'import json,os;st=json.load(open(os.environ["SURFACE_TEST_WIN_STATE"]));assert st["pinned"] is False and st["workspace"]=="special:synapse-surface", st'
grep -Fq 'hl.dsp.window.move({ workspace = "special:synapse-surface", follow = false, window = "address:0x55a94abbdf30" })' "$SURFACE_TEST_HYPR_DISPATCH"

wr=$("$binary" restore --format json)
printf '%s' "$wr" | python3 -c 'import json,sys;j=json.load(sys.stdin);assert j["state"]=="hidden" and j["action"]=="restore"'
python3 -c 'import json,os;st=json.load(open(os.environ["SURFACE_TEST_WIN_STATE"]));assert st["floating"] is False and st["pinned"] is False and st["workspace"]=="2", st'
grep -Fq 'hl.dsp.window.float({ action = "off", window = "address:0x55a94abbdf30" })' "$SURFACE_TEST_HYPR_DISPATCH"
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
