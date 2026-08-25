# Synapse Surface

Synapse Surface is the generic C17 broker and layer-shell host for a replaceable
desktop drawer. It owns four-finger swipe semantics, exact output anchoring,
reveal animation and overview delegation. It does not implement or depend on
coding-harness logic.

The current declarative provider is a terminal argv. The overlay host runs it in
VTE; a future terminal or WebKit provider can replace Harness without changing
touchpad bindings or drawer geometry.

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
to Harness. The C host uses the overlay layer above the shell bar, anchors to the
exact left/right/top output edges, and animates height over 240 ms independently
of global Hyprland animations. Provider replacement changes only provider data,
not input bindings.
