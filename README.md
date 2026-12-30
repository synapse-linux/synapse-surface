<!-- SPDX-License-Identifier: MIT -->
# Synapse Surface

First-party source is MIT. See [license authority](docs/LICENSE-AUTHORITY.md)
for the candidate provenance and the separate dependency/release boundaries.

Synapse Surface is the generic C17 broker and layer-shell host for a replaceable
desktop drawer. It owns four-finger swipe semantics, exact output anchoring,
reveal animation and overview delegation. It does not implement or depend on
coding-harness logic.

The shipped declarative provider invokes `/usr/bin/herdr` without a subcommand.
Herdr 0.8.2 documents that command as launch/attach to its persistent session;
`ui` is not appended and monolithic `--no-session` mode is not selected. The
VTE host and gesture bindings remain provider-neutral. `org.synapse.Surface.Herdr`
is an owned integration identifier, not a claim that upstream ships that desktop file.

This is a source candidate, not a live migration. Install the separately qualified
Herdr package before selecting this configuration. `status` reports configuration
and persisted drawer state, not executable availability or functional readiness.
The existing host protocol does not acknowledge provider readiness; native failure,
focus, resize and hide/reopen acceptance remain deployment gates. Do not fall back
to Harness silently or treat a successful control write as a ready Herdr client.

A running host retains the provider loaded at startup. Replacing this file does
not migrate that host or existing Harness sessions. Inventory overrides and active
sessions, retain the previous artifacts, and arrange an explicitly authorized host
transition without restarting Hyprland or terminating sessions. Herdr uses its own
state; automatic import of Harness sessions is not claimed. Canonical packaging,
source-license migration and physical acceptance remain separate release gates.

## Semantics

```text
overview open + down -> close overview and remain hidden
hidden + down -> reveal provider downward from the top at half height
half   + down -> fullscreen provider
half/full + up -> hide provider without terminating it
hidden + up -> delegate to synapse-workspaces overview show
```

The provider remains alive while hidden. Its own workers and sessions are not
terminated by drawer transitions.

## CLI

```sh
synapse-surface status --format json
synapse-surface swipe down --format json
synapse-surface swipe up --format json
```

Outputs use `synapse.surface/v1`. Provider data uses
`synapse.surface.provider/v1`, an absolute direct-argv executable, bounded
arguments, a validated desktop id and a validated Wayland window class. No
provider value is shell-evaluated.

## Build

```sh
make CORE_ROOT=/path/to/staged-libsynapse-core clean all test
```

Dependencies: `libsynapse-core`, `json-c`, GTK3, VTE3 and
`gtk-layer-shell`. The release build targets the official x86-64 baseline.

`data/60-synapse-surface.conf` is the current Hyprland 0.56 compatibility
integration. It binds four-finger vertical gestures to this generic broker—not
to Herdr or Harness. The C host uses the overlay layer above the shell bar, anchors to the
exact left/right/top output edges, and animates height over 240 ms independently
of global Hyprland animations. Provider replacement changes only provider data,
not input bindings.
