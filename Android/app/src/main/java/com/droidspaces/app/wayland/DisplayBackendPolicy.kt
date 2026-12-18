package com.droidspaces.app.wayland

/**
 * Context: Shared display backend selection policy.
 *
 * Anland, Termux X11 and Wayland are mutually exclusive.
 * Used by container settings, global settings and navigation.
 */
object DisplayBackendPolicy {

    data class State(
        val anland: Boolean,
        val termuxX11: Boolean,
        val wayland: Boolean
    )

    fun resolve(
        anland: Boolean,
        termuxX11: Boolean,
        waylandRequested: Boolean
    ): State {
        val alternativeDisplay = anland || termuxX11

        return State(
            anland = anland,
            termuxX11 = termuxX11,
            wayland = waylandRequested && !alternativeDisplay
        )
    }

    fun canEnableWayland(
        anland: Boolean,
        termuxX11: Boolean
    ): Boolean = !anland && !termuxX11

    fun canEnableAnland(
        termuxX11: Boolean,
        wayland: Boolean
    ): Boolean = !termuxX11 && !wayland

    fun canEnableTermuxX11(
        anland: Boolean,
        wayland: Boolean
    ): Boolean = !anland && !wayland
}
