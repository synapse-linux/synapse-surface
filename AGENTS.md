<!-- SPDX-License-Identifier: MIT -->
# Synapse Surface agent contract

- This project is a generic layer-shell surface broker; never embed Harness,
  DeepSeek or another provider's business logic in C.
- Current providers are declarative, versioned data with bounded direct argv.
- Never shell-evaluate provider arguments, desktop ids, classes or actions.
- Swipes are idempotent semantic actions over hidden/half/full state.
- Hiding a provider never terminates it or its sessions.
- Up while hidden delegates to the overview provider; it must not reopen the
  drawer.
- Runtime state and locks are user-owned mode 0600 under a mode-0700 directory.
- Provider configuration must be a protected regular file and reject unknown
  schema majors.
- The overlay must anchor to exact output edges, cover the upper shell bar,
  animate from the top and release keyboard focus completely when hidden.
- Hyprland gesture integration is version-gated, linted before reload and
  deployed with an exact rollback copy.
- Do not change Wi-Fi, restart Hyprland, terminate unrelated windows or bypass
  shortcut inhibitors.
- Build with strict GCC, Clang, sanitizers, analyzer and x86-64-baseline gates.
