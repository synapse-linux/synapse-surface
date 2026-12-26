<!-- SPDX-License-Identifier: MIT -->
# Synapse Surface

[![License: MIT](https://img.shields.io/badge/license-MIT-blue)](LICENSE)

Synapse Surface (`0.1.0-alpha.6` source candidate) is a generic C17 broker and
Wayland overlay layer-shell host for a replaceable desktop drawer. It owns
four-finger vertical swipe semantics, exact output edge anchoring, 240 ms
reveal/hide animation, and workspace overview delegation without embedding
provider-specific business logic.

## Features

- **Provider-neutral C17 broker** — loads a declarative
  `synapse.surface.provider/v1` JSON manifest with bounded direct `argv` and
  zero shell evaluation.
- **Idempotent 4-finger swipe state machine** — transitions deterministically
  across `hidden`, `half`, and `full` states with `flock`-serialized atomic
  persistence (`0700` runtime directory, `0600` state and socket files).
- **Overlay layer-shell VTE host** — anchors cleanly to the top, left, and right
  output edges above the shell bar using GTK3, `vte-2.91`, and
  `gtk-layer-shell-0`, animating height over 240 ms independently of global
  compositor animations.
- **Session preservation on hide** — hiding the drawer releases exclusive
  keyboard focus and hides the window without terminating the hosted terminal
  provider or its sessions.
- **Workspace overview handoff** — delegates swipe-up from `hidden` and
  preemptive swipe-down dismissal to `synapse-workspaces`.
- **Stable JSON/text CLI contract** — emits deterministic `en_US` output and
  versioned `synapse.surface/v1` JSON responses.

## Quick Start

### Prerequisites

- C17 toolchain (`gcc` or `clang`) and `pkg-config`
- `libsynapse-core`, `json-c`, `gtk+-3.0`, `vte-2.91`, and `gtk-layer-shell-0`
- Wayland compositor supporting `wlr-layer-shell-unstable-v1` (Hyprland 0.56
  profile shipped in `data/60-synapse-surface.conf`)
- A separately qualified terminal provider matching `data/provider.json`
  (candidate selects `/usr/bin/herdr`)

### Build & Test

```sh
make CORE_ROOT=/path/to/staged-libsynapse-core clean all test
```

> **Note:** The release build targets the official `x86-64` baseline. Automated
> tests (`tests/test_distribution.py`, `tests/run.sh`, and
> `tests/provider_contract.py`) verify licensing, CLI/state contracts, and
> provider validation offline; live rendering, focus, resize, and provider
> readiness remain separate deployment gates.

### CLI Usage

```sh
synapse-surface --version
synapse-surface status --format json
synapse-surface swipe down --format json
synapse-surface swipe up --format json
```

### Swipe Semantics

```text
overview open + down -> close overview and remain hidden
hidden + down        -> reveal provider at half height
half   + down        -> expand provider to full height
half/full + up       -> hide provider without terminating it
hidden + up          -> delegate to synapse-workspaces overview show
```

## Documentation

- **[User Manual](docs/usermanual/index.adoc)** — swipe workflows,
  `provider.json` configuration, CLI controls, session preservation, and
  troubleshooting.
- **[Architecture (arc42)](docs/arc42/arc42-template.adoc)** — system context,
  building blocks, runtime and deployment C4 diagrams, ADRs, ISO/IEC 25010
  quality scenarios, risks/technical debt, glossary, and appendices (including
  [license provenance](docs/LICENSE-AUTHORITY.md),
  [provider configuration](data/provider.json),
  [changelog](CHANGELOG.md), and [agent contract](AGENTS.md)).

## Contributing

Follow the workspace Git Flow rules and repository engineering constraints in
[AGENTS.md](AGENTS.md). All first-party files must carry
`SPDX-License-Identifier: MIT` and pass `make test`.

## License

First-party source is licensed under the [MIT License](LICENSE). Third-party
dependencies and separately installed terminal providers retain their own
licenses; see [docs/LICENSE-AUTHORITY.md](docs/LICENSE-AUTHORITY.md).
