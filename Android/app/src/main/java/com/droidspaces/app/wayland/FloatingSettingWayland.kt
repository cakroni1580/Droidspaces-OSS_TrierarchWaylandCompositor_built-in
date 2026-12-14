package com.droidspaces.app.wayland

import android.app.AlertDialog
import android.content.Context
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.TextView
import android.widget.Toast

/**
 * CONTEXT NOTE:
 * Pengaturan runtime compositor dipisahkan dari FloatingActionMenuView.
 *
 * Buffer mode dan desktop scale diterapkan melalui restart native server.
 * Preferensi hanya disimpan jika restart berhasil.
 */
object FloatingSettingWayland {

    private val scaleValues = listOf(
        100, 125, 150, 175, 200, 225, 250
    )

    fun show(context: Context) {
        val currentMode = WaylandBridge.savedBufferMode(context)
        val currentScale = WaylandBridge.savedDesktopScale(context)

        val root = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(
                context.dp(24),
                context.dp(8),
                context.dp(24),
                context.dp(8)
            )
        }

        root.addView(TextView(context).apply {
            text = "Buffer mode"
            textSize = 16f
        })

        val bufferGroup = RadioGroup(context).apply {
            orientation = RadioGroup.VERTICAL
        }

        bufferGroup.addView(RadioButton(context).apply {
            id = ID_DMABUF
            text = "DMA-BUF"
            isChecked = currentMode == WaylandBridge.BUFFER_DMABUF
        })

        bufferGroup.addView(RadioButton(context).apply {
            id = ID_SHM
            text = "SHM (CPU)"
            isChecked = currentMode == WaylandBridge.BUFFER_SHM
        })

        root.addView(bufferGroup)

        root.addView(TextView(context).apply {
            text = "Desktop scale"
            textSize = 16f
            setPadding(0, context.dp(16), 0, context.dp(4))
        })

        val scaleGroup = RadioGroup(context).apply {
            orientation = RadioGroup.VERTICAL
        }

        scaleValues.forEachIndexed { index, scale ->
            scaleGroup.addView(RadioButton(context).apply {
                id = ID_SCALE_BASE + index
                text = "$scale%"
                isChecked = currentScale == scale
            })
        }

        root.addView(scaleGroup)

        AlertDialog.Builder(context)
            .setTitle("Wayland Settings")
            .setView(root)
            .setNegativeButton("Cancel", null)
            .setPositiveButton("Apply & Restart") { _, _ ->

                val selectedMode = when (bufferGroup.checkedRadioButtonId) {
                    ID_SHM -> WaylandBridge.BUFFER_SHM
                    else -> WaylandBridge.BUFFER_DMABUF
                }

                val selectedScale = scaleValues.getOrElse(
                    scaleGroup.checkedRadioButtonId - ID_SCALE_BASE
                ) {
                    currentScale
                }

                if (selectedMode == currentMode &&
                    selectedScale == currentScale
                ) {
                    return@setPositiveButton
                }

                val started = WaylandBridge.restart(
                    context = context.applicationContext,
                    bufferMode = selectedMode,
                    desktopScalePercent = selectedScale
                )

                Toast.makeText(
                    context,
                    if (started) {
                        "Wayland: $selectedMode, $selectedScale%"
                    } else {
                        "Wayland restart failed"
                    },
                    Toast.LENGTH_LONG
                ).show()
            }
            .show()
    }

    private fun Context.dp(value: Int): Int =
        (value * resources.displayMetrics.density).toInt()

    private const val ID_DMABUF = 101
    private const val ID_SHM = 102
    private const val ID_SCALE_BASE = 200
}
