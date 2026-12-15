
package com.droidspaces.app.wayland

import android.app.AlertDialog
import android.content.Context
import android.util.Log
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.TextView
import android.widget.Toast

/**
 * CONTEXT NOTE:
 * Pengaturan runtime compositor dipisahkan dari FloatingActionMenuView.
 *
 * Renderer, buffer mode, dan desktop scale diterapkan melalui restart
 * native Wayland host.
 *
 * VirGL server berjalan pada Android host, bukan Debian guest.
 */
object FloatingSettingWayland {

    private const val TAG = "FloatingSettingWayland"

    private const val ID_DMABUF = 101
    private const val ID_SHM = 102
    private const val ID_SCALE_BASE = 200
    private const val ID_RENDERER_BASE = 300

    private val scaleValues = listOf(
        100, 125, 150, 175, 200, 225, 250
    )

    fun show(context: Context) {
        val appContext = context.applicationContext

        val currentMode = WaylandBridge.savedBufferMode(appContext)
        val currentScale = WaylandBridge.savedDesktopScale(appContext)
        val currentRenderer = RendererSettingWayland.savedRenderer(appContext)

        val root = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(
                context.dp(24),
                context.dp(8),
                context.dp(24),
                context.dp(8)
            )
        }

        // Renderer selection.
        root.addView(TextView(context).apply {
            text = "Graphics renderer"
            textSize = 16f
        })

        val rendererGroup = RadioGroup(context).apply {
            orientation = RadioGroup.VERTICAL
        }

        RendererSettingWayland.options.forEachIndexed { index, renderer ->
            rendererGroup.addView(
                RadioButton(context).apply {
                    id = ID_RENDERER_BASE + index
                    text = renderer.label
                    isChecked = currentRenderer == renderer.value
                }
            )
        }

        root.addView(rendererGroup)

        // Buffer mode selection.
        root.addView(TextView(context).apply {
            text = "Buffer mode"
            textSize = 16f
            setPadding(0, context.dp(16), 0, context.dp(4))
        })

        val bufferGroup = RadioGroup(context).apply {
            orientation = RadioGroup.VERTICAL
        }

        bufferGroup.addView(
            RadioButton(context).apply {
                id = ID_DMABUF
                text = "DMA-BUF"
                isChecked = currentMode == WaylandBridge.BUFFER_DMABUF
            }
        )

        bufferGroup.addView(
            RadioButton(context).apply {
                id = ID_SHM
                text = "SHM (CPU)"
                isChecked = currentMode == WaylandBridge.BUFFER_SHM
            }
        )

        root.addView(bufferGroup)

        // Desktop scale selection.
        root.addView(TextView(context).apply {
            text = "Desktop scale"
            textSize = 16f
            setPadding(0, context.dp(16), 0, context.dp(4))
        })

        val scaleGroup = RadioGroup(context).apply {
            orientation = RadioGroup.VERTICAL
        }

        scaleValues.forEachIndexed { index, scale ->
            scaleGroup.addView(
                RadioButton(context).apply {
                    id = ID_SCALE_BASE + index
                    text = "$scale%"
                    isChecked = currentScale == scale
                }
            )
        }

        root.addView(scaleGroup)

        AlertDialog.Builder(context)
            .setTitle("Wayland Settings")
            .setView(root)
            .setNegativeButton("Cancel", null)
            .setPositiveButton("Apply") { _, _ ->

                val selectedMode = when (bufferGroup.checkedRadioButtonId) {
                    ID_SHM -> WaylandBridge.BUFFER_SHM
                    else -> WaylandBridge.BUFFER_DMABUF
                }

                val selectedScale = scaleValues.getOrElse(
                    scaleGroup.checkedRadioButtonId - ID_SCALE_BASE
                ) {
                    currentScale
                }

                val selectedRenderer = RendererSettingWayland.options
                    .getOrNull(
                        rendererGroup.checkedRadioButtonId - ID_RENDERER_BASE
                    )
                    ?.value ?: currentRenderer

                // Calculate configuration changes exactly once.
                val rendererChanged = selectedRenderer != currentRenderer

                val runtimeChanged =
                    selectedMode != currentMode ||
                    selectedScale != currentScale

                if (!rendererChanged && !runtimeChanged) {
                    return@setPositiveButton
                }

                val wasVirglRunning = VirglHostController.isRunning()
                var virglStartedByThisApply = false

                try {
                    // PHASE 1:
                    // Prepare Android-side VirGL host before Wayland restart.
                    if (selectedRenderer == "virgl") {

                        if (selectedMode == WaylandBridge.BUFFER_DMABUF) {
                            GbmShimRuntime.prepare(appContext)
                        }

                        if (!wasVirglRunning) {
                            VirglHostController.start(appContext)
                            virglStartedByThisApply = true
                        }
                    }

                    // PHASE 2:
                    // Save renderer before native restart.
                    // wayland.c reads this preference during setup.
                    if (rendererChanged) {
                        RendererSettingWayland.saveRenderer(
                            appContext,
                            selectedRenderer
                        )
                    }

                    // PHASE 3:
                    // Renderer changes also require a native restart.
                    val started = WaylandBridge.restart(
                        context = appContext,
                        bufferMode = selectedMode,
                        desktopScalePercent = selectedScale
                    )

                    if (!started) {
                        // Restore previous renderer preference.
                        if (rendererChanged) {
                            RendererSettingWayland.saveRenderer(
                                appContext,
                                currentRenderer
                            )
                        }

                        // Stop only a server started by this Apply operation.
                        if (virglStartedByThisApply) {
                            VirglHostController.stop()
                        }

                        Toast.makeText(
                            context,
                            "Wayland restart failed. Previous renderer restored.",
                            Toast.LENGTH_LONG
                        ).show()

                        return@setPositiveButton
                    }

                    // PHASE 4:
                    // Stop VirGL only after switching away successfully.
                    if (
                        currentRenderer == "virgl" &&
                        selectedRenderer != "virgl"
                    ) {
                        VirglHostController.stop()
                    }

                    Toast.makeText(
                        context,
                        "Renderer: $selectedRenderer\n" +
                            "Buffer: $selectedMode\n" +
                            "Scale: $selectedScale%",
                        Toast.LENGTH_LONG
                    ).show()

                } catch (e: Exception) {

                    // Roll back renderer preference on exception.
                    if (rendererChanged) {
                        RendererSettingWayland.saveRenderer(
                            appContext,
                            currentRenderer
                        )
                    }

                    if (virglStartedByThisApply) {
                        VirglHostController.stop()
                    }

                    Log.e(
                        TAG,
                        "Failed to apply Wayland settings",
                        e
                    )

                    Toast.makeText(
                        context,
                        "Failed to apply settings: ${e.message}",
                        Toast.LENGTH_LONG
                    ).show()
                }
            }
            .show()
    }

    /**
     * CONTEXT NOTE:
     * Density conversion remains local to this settings controller.
     */
    private fun Context.dp(value: Int): Int {
        return (value * resources.displayMetrics.density).toInt()
    }
}
