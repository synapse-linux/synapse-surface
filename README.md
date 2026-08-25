# Synapse Surface

Synapse Surface is the generic C17 broker for a replaceable desktop drawer. It
owns four-finger swipe semantics, the `special:synapse-drawer` container and
overview delegation. It does not implement or depend on coding-harness logic.

The Alpha 1 provider configuration points to `org.synapse.Harness.Manager`, but
that is declarative data. A future provider can replace Harness without changing
touchpad bindings or the broker binary.

## Semantics

```text
hidden + down -> launch/show provider at half height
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

Dependencies: `libsynapse-core` and `json-c`. The release build targets the
official x86-64 baseline.

`data/60-synapse-surface.conf` is the current Hyprland 0.56 compatibility
integration. It binds four-finger vertical gestures to this generic broker—not
to Harness. The C broker moves the configured provider to its special workspace
and applies top-aligned 50% geometry through bounded direct Hyprland dispatches,
avoiding deprecated provider-specific window rules. Provider replacement changes
only provider data, not input bindings.
