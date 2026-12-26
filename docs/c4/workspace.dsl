// SPDX-License-Identifier: MIT
workspace "Synapse Surface" "C17 generic layer-shell drawer broker and VTE host (0.1.0-alpha.6)" {

    model {
        user = person "Desktop User" "Interacts with the desktop drawer via 4-finger trackpad swipes or the synapse-surface CLI."

        hyprland = softwareSystem "Hyprland Compositor" "Wayland compositor (0.56 profile) delivering 4-finger gesture bindings and wlr-layer-shell-unstable-v1 overlay presentation." "External"
        workspaces = softwareSystem "synapse-workspaces" "Workspace overview broker invoked on swipe up from hidden and preemptive dismiss on swipe down." "External"
        providerApp = softwareSystem "Terminal Provider" "Replaceable terminal executable selected declaratively via provider.json (candidate: /usr/bin/herdr)." "External"
        runtimeFs = softwareSystem "XDG Runtime Storage" "Per-user mode-0700 runtime directory storing mode-0600 state, lock, and Unix control socket." "External"

        surface = softwareSystem "Synapse Surface" "Generic C17 broker and GTK3/VTE3/gtk-layer-shell overlay drawer host." {
            cliBroker = container "CLI & Swipe State Broker" "Handles status/swipe/--version commands, validates provider.json, serializes state via flock, delegates overview, and dispatches host commands." "C17, json-c, libsynapse-core"
            layerHost = container "Overlay Layer-Shell & VTE Host" "Detached _host process hosting a borderless overlay layer-shell window with VteTerminal, 240 ms ease-out animation, and bounded respawn." "C17, GTK3, vte-2.91, gtk-layer-shell-0"
            providerCfg = container "Declarative Provider Config" "Protected regular JSON file (synapse.surface.provider/v1) declaring provider id, desktopId, kind=terminal, and bounded direct argv." "JSON (data/provider.json)"
            hyprConf = container "Hyprland Gesture Profile" "Version-gated 4-finger vertical gesture bindings targeting /usr/bin/synapse-surface." "Hyprland Config (data/60-synapse-surface.conf)"
        }

        // System context relationships
        user -> hyprland "Performs 4-finger vertical trackpad swipes"
        user -> surface "Invokes CLI commands and interacts with hosted terminal"
        hyprland -> surface "Executes swipe down/up via gesture dispatcher"
        surface -> hyprland "Renders overlay layer-shell surface and requests keyboard focus"
        surface -> workspaces "Executes overview dismiss / overview show via direct execv"
        surface -> providerApp "Spawns via VTE PTY using bounded direct argv"
        surface -> runtimeFs "Reads/writes atomic state, acquires flock, serves control.sock"

        // Container relationships
        user -> cliBroker "Runs status, swipe, --version"
        hyprConf -> hyprland "Configures 4-finger down/up gesture dispatchers"
        hyprland -> cliBroker "Executes /usr/bin/synapse-surface swipe down|up"
        cliBroker -> providerCfg "Validates protected regular file and schema v1"
        layerHost -> providerCfg "Loads provider argv at host startup"
        cliBroker -> runtimeFs "Locks lock, reads/writes state (0600)"
        cliBroker -> layerHost "Spawns detached _host if needed; sends SHOW_HALF/SHOW_FULL/HIDE over control.sock"
        cliBroker -> workspaces "Runs overview dismiss / overview show"
        layerHost -> hyprland "Anchors TOP|LEFT|RIGHT overlay surface and animates height"
        layerHost -> providerApp "Spawns and retains PTY session across hides"
        user -> layerHost "Types into focused VTE terminal when visible"

        deploymentEnvironment "Wayland Desktop Session" {
            desktopNode = deploymentNode "Linux x86-64 User Session" "Wayland session with Hyprland 0.56+ and XDG_RUNTIME_DIR" {
                usrShare = deploymentNode "Static System Data (/usr/share/synapse-surface)" "Root-owned read-only packaged assets (0644)" {
                    containerInstance providerCfg
                    containerInstance hyprConf
                }
                cliProcess = deploymentNode "Short-Lived Broker Process (/usr/bin/synapse-surface)" "Invoked per gesture or CLI call" {
                    containerInstance cliBroker
                }
                hostProcess = deploymentNode "Detached Host Process (/usr/bin/synapse-surface _host)" "Session-scoped GTK3/VTE overlay daemon launched lazily via setsid()" {
                    containerInstance layerHost
                }
                runtimeNode = deploymentNode "Per-User Runtime Dir ($XDG_RUNTIME_DIR/synapse-surface)" "Mode 0700 directory; state, lock, control.sock mode 0600" {
                    softwareSystemInstance runtimeFs
                }
                compositorNode = deploymentNode "Wayland Compositor Process" "Hyprland with wlr-layer-shell-unstable-v1" {
                    softwareSystemInstance hyprland
                }
                childNode = deploymentNode "VTE PTY Child Process" "Hosted terminal provider (candidate: /usr/bin/herdr)" {
                    softwareSystemInstance providerApp
                }
                workspacesNode = deploymentNode "Overview Broker Process" "synapse-workspaces executable resolved on PATH" {
                    softwareSystemInstance workspaces
                }
            }
        }
    }

    views {
        systemContext surface "SystemContext" "System context diagram for Synapse Surface." {
            include *
            autoLayout
        }

        container surface "Containers" "Building blocks inside Synapse Surface." {
            include *
            autoLayout
        }

        dynamic surface "RuntimeSwipe" "Swipe down from hidden with overview check, lazy host launch, and 240 ms reveal." {
            user -> hyprland "1. Performs 4-finger swipe down"
            hyprland -> cliBroker "2. Executes synapse-surface swipe down"
            cliBroker -> providerCfg "3. Validates provider.json (lstat + schema v1)"
            cliBroker -> runtimeFs "4. Acquires flock(LOCK_EX) and reads state (hidden)"
            cliBroker -> workspaces "5. Probes synapse-workspaces overview dismiss"
            cliBroker -> layerHost "6. Connects to control.sock (or launches _host) and sends SHOW_HALF"
            layerHost -> hyprland "7. Maps overlay, takes exclusive focus, animates 240 ms to half height"
            cliBroker -> runtimeFs "8. Atomically writes half (0600) and releases flock"
            autoLayout
        }

        deployment surface "Wayland Desktop Session" "Deployment" "Runtime process and filesystem mapping on a Linux x86-64 Wayland desktop." {
            include *
            autoLayout
        }

        theme default
    }
}
