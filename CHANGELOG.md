<!-- SPDX-License-Identifier: MIT -->
# Changelog

## 0.1.0-alpha.7

- Add provider-neutral `window` provider kind (`windowClass`) for native Wayland
  applications using Hyprland Lua/legacy dispatchers (`half`, `full`, `hidden` in
  `special:synapse-surface`, and `restore` for desktop-menu activation) while
  preserving `terminal` VTE overlay providers.
- Configure `data/provider.json` for `herdr-app` (`/usr/bin/synapse-herdr`,
  `windowClass: "herdr-app"`).

## 0.1.0-alpha.6 — unreleased

- Migrate reviewed first-party source to MIT; preserve dependency ownership and
  add source-distribution checks. This is not package or native admission.

- Select Herdr through the terminal provider data using its verified launch/attach
  command, with an owned integration identity and no changes to gesture routing.
- Add offline provider identity/schema/argument/permission regressions.
- Document configuration versus readiness, running-host migration and retained
  Harness sessions. No live replacement or release qualification is claimed.

## 0.1.0-alpha.5

- Dismiss an open workspace overview before handling hidden/down as a drawer
  reveal, preventing one close gesture from opening the Pi provider.
- Keep overview detection delegated through the `synapse-workspaces` broker.

## 0.1.0-alpha.4

- Replace special-workspace window geometry with an exact overlay layer-shell
  host that covers the shell bar without side overflow.
- Animate show, expand and hide over 240 ms even when Hyprland animations are
  globally disabled.
- Host the replaceable terminal provider in VTE and retain it while hidden.

## 0.1.0-alpha.3

- Keep Hyprland dispatcher acknowledgements out of text and JSON contracts.

## 0.1.0-alpha.2

- Move special-workspace placement and half-height geometry into the generic C
  broker through bounded direct Hyprland dispatches.
- Remove deprecated provider-specific window rules from the gesture profile.
- Derive logical half-height geometry from the provider monitor and scale.

## 0.1.0-alpha.1

- Add generic replaceable drawer provider contract.
- Add hidden/half/full four-finger swipe state machine.
- Add direct-argv provider launch and bounded Hyprland IPC.
- Add overview delegation without a Harness dependency.
- Add current Harness provider data and Hyprland 0.56 compatibility profile.
